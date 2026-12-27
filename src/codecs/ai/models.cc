/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/ai/models.hpp"
#include "core/work_queue.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <curl/curl.h>
#include <fcntl.h>
#include <format>
#include <fstream>
#include <glib/gi18n.h>
#include <iomanip>
#include <json-glib/json-glib.h>

#ifdef DT_AI_ARCHIVES
#include <archive.h>
#include <archive_entry.h>
#endif

namespace dt::ai
{
namespace fs = std::filesystem;

namespace
{
constexpr std::size_t limit = std::size_t (1) << 30;
constexpr auto receipt = ".installed";
void
_name (std::string_view value)
{
  if (value.empty () || value.size () > 200 || value.starts_with ('.')
      || !std::ranges::all_of (value,
                               [] (char c)
                                 {
                                   return g_ascii_isalnum (c) || c == '_'
                                          || c == '-' || c == '.';
                                 }))
    throw std::invalid_argument (_ ("invalid model or file name"));
}
asset_id
_digest (std::string_view hex)
{
  asset_id id;
  if (hex.size () != 64)
    throw std::invalid_argument (_ ("invalid model checksum"));
  for (auto &b : id.bytes)
    {
      auto [end, error]
          = std::from_chars (hex.data (), hex.data () + 2, b, 16);
      if (error != std::errc{} || end != hex.data () + 2)
        throw std::invalid_argument (_ ("invalid model checksum"));
      hex.remove_prefix (2);
    }
  return id;
}
JsonObject *
_object (JsonNode *node)
{
  if (!node || !JSON_NODE_HOLDS_OBJECT (node))
    throw std::invalid_argument (_ ("invalid model description"));
  return json_node_get_object (node);
}
auto
_description (const pinned_asset &data)
{
  std::unique_ptr<JsonParser, decltype (&g_object_unref)> parser (
      json_parser_new (), g_object_unref);
  auto bytes = data.bytes ();
  if (bytes.size () > 4 * 1024 * 1024
      || !json_parser_load_from_data (
          parser.get (), reinterpret_cast<const char *> (bytes.data ()),
          gssize (bytes.size ()), nullptr))
    throw std::invalid_argument (_ ("invalid model description"));
  return parser;
}
std::string
_text (JsonObject *object, const char *key, std::string fallback = {})
{
  auto *value = json_object_get_member (object, key);
  if (!value || JSON_NODE_HOLDS_NULL (value))
    return fallback;
  if (json_node_get_value_type (value) != G_TYPE_STRING)
    throw std::invalid_argument (_ ("invalid model description"));
  return json_node_get_string (value);
}

int
_tile (JsonObject *object)
{
  auto *sizes = json_object_get_member (object, "input_sizes");
  if (!sizes)
    return 0;
  if (!JSON_NODE_HOLDS_ARRAY (sizes))
    throw std::invalid_argument (_ ("invalid model dimensions"));
  auto *array = json_node_get_array (sizes);
  if (!json_array_get_length (array))
    return 0;
  auto *first = json_array_get_element (array, 0);
  if (json_node_get_value_type (first) != G_TYPE_INT64
      || json_node_get_int (first) < 1 || json_node_get_int (first) > 8192)
    throw std::invalid_argument (_ ("invalid model dimensions"));
  return int (json_node_get_int (first));
}

float
_mean (JsonNode *value)
{
  if (JSON_NODE_HOLDS_NULL (value))
    return 0;
  const auto type = json_node_get_value_type (value);
  if (type == G_TYPE_DOUBLE || type == G_TYPE_INT64)
    return float (json_node_get_double (value));
  if (type == G_TYPE_STRING)
    {
      const std::string_view text = json_node_get_string (value);
      if (text == "null" || text == "none")
        return 0;
      const auto end = text.data () + text.size ();
      float number;
      const auto result = std::from_chars (text.data (), end, number);
      if (result.ec == std::errc{} && result.ptr == end
          && std::isfinite (number))
        return number;
    }
  return raw_variant{}.target_mean;
}

raw_variant
_variant (JsonObject *settings, const std::string &kind)
{
  const bool bayer = kind == "bayer";
  raw_variant v;
  if (bayer)
    {
      v.balance = white_balance::daylight;
      v.primaries = DT_COLORSPACE_NONE;
      v.target_mean = 0;
      v.force_rggb = v.mirror_cropped = true;
    }
  const auto stem = "model_" + kind;
  auto *node = json_object_get_member (settings, stem.c_str ());
  if (node)
    {
      auto *raw = _object (node);
      const auto expected = kind + "_v1";
      if (_text (raw, "input_kind", expected) != expected)
        throw std::invalid_argument (_ ("incompatible raw model"));
      v.tile = _tile (raw);
      v.match_gain = _text (raw, "output_scale") != "absolute";
      const auto wb = _text (raw, "wb_norm");
      if (wb == "none")
        v.balance = white_balance::none;
      else if (wb == "as_shot")
        v.balance = white_balance::as_shot;
      else if (wb == "daylight")
        v.balance = white_balance::daylight;
      if (bayer)
        {
          v.force_rggb = _text (raw, "bayer_orientation") != "native";
          v.mirror_cropped
              = v.force_rggb && _text (raw, "edge_pad") != "mirror";
        }
      else
        {
          const auto cs = _text (raw, "input_colorspace");
          if (cs == "camRGB")
            v.primaries = DT_COLORSPACE_NONE;
          else if (cs == "srgb_linear")
            v.primaries = DT_COLORSPACE_LIN_REC709;
          if (auto *mean = json_object_get_member (raw, "target_mean"))
            v.target_mean = _mean (mean);
        }
    }
  if (!v.tile)
    v.tile = _tile (settings);
  return v;
}

model
_describe (const pinned_asset &data)
{
  auto doc = _description (data);
  auto *config = _object (json_parser_get_root (doc.get ()));
  model m;
  m.id = _text (config, "id");
  _name (m.id);
  m.name = _text (config, "name", m.id);
  m.task = _text (config, "task");
  m.arch = _text (config, "arch");
  m.version = _text (config, "version");
  if (_text (config, "backend", "onnx") != "onnx"
      || (m.task != "denoise" && m.task != "rawdenoise" && m.task != "upscale"
          && m.task != "mask"))
    throw std::invalid_argument (_ ("unsupported AI model"));
  auto *card = json_object_get_member (config, "model_card");
  m.license = _text (card ? _object (card) : config, "license",
                     _ ("license unknown"));
  m.source = _text (card ? _object (card) : config, "source");
  if (auto *attributes = json_object_get_member (config, "attributes"))
    {
      auto *settings = _object (attributes);
      if (m.task == "rawdenoise")
        for (const std::string kind : { "bayer", "linear", "xtrans" })
          m.raw.emplace ("model_" + kind, _variant (settings, kind));
      auto size = json_object_get_int_member_with_default (settings,
                                                           "input_size", 1024);
      if (size < 1 || size > 8192)
        throw std::invalid_argument (_ ("invalid model dimensions"));
      m.input_size = int (size);
      m.shadow_boost = json_object_get_boolean_member_with_default (
          settings, "shadow_boost", false);
    }
  return m;
}

pinned_asset
_read (const fs::path &path)
{
  if (!fs::is_regular_file (fs::symlink_status (path))
      || fs::file_size (path) > limit)
    throw std::invalid_argument (_ ("invalid model file"));
  auto data = pinned_asset::read (path);
  if (!data)
    throw std::runtime_error (_ ("cannot read model file"));
  return *data;
}

model
_installed (const fs::path &directory)
{
  if (!fs::is_directory (fs::symlink_status (directory)))
    throw std::invalid_argument (_ ("invalid model folder"));
  std::ifstream in (directory / receipt);
  std::string origin, name, hex;
  asset_manifest files;
  if (!(in >> std::quoted (origin)))
    throw std::invalid_argument (_ ("missing model installation record"));
  while (in >> name)
    {
      _name (name);
      if (!(in >> hex)
          || !files
                  .emplace (name,
                            asset_reference{ directory / name, _digest (hex) })
                  .second)
        throw std::invalid_argument (_ ("invalid model installation record"));
    }
  if (!files.contains ("config.json"))
    throw std::invalid_argument (_ ("missing model configuration"));
  auto m = _describe (bind_asset (files.at ("config.json")));
  if (m.id != directory.filename ())
    throw std::invalid_argument (_ ("model identifier mismatch"));
  m.origin = std::move (origin);
  m.files = std::move (files);
  return m;
}

void
_owned (const fs::path &dir, const model &m)
{
  for (const auto &file : fs::directory_iterator (dir))
    {
      const auto name = file.path ().filename ().string ();
      if (!fs::is_regular_file (file.symlink_status ())
          || (name != receipt && !m.files.contains (name)))
        throw std::invalid_argument (_ ("unmanaged files in model folder"));
    }
}

struct staging
{
  fs::path dir;
  explicit staging (const fs::path &root)
  {
    fs::create_directories (root);
    auto tmp = (root / ".install-XXXXXX").string ();
    if (!mkdtemp (tmp.data ()))
      throw std::system_error (errno, std::generic_category ());
    dir = std::move (tmp);
  }
  ~staging ()
  {
    std::error_code ec;
    fs::remove_all (dir, ec);
  }
  staging (const staging &) = delete;
};

model
_install (const fs::path &root, const asset_pack &files,
          const std::string &source, std::stop_token stop,
          const release *expected = nullptr)
{
  if (!files.contains ("config.json"))
    throw std::invalid_argument (_ ("missing model configuration"));
  auto m = _describe (files.at ("config.json"));
  if (expected && (expected->id != m.id || expected->version != m.version))
    throw std::invalid_argument (_ ("model release mismatch"));
  auto target = root / m.id;
  m.origin = source;
  std::ostringstream record;
  record << std::quoted (source) << '\n';
  staging tmp (root);
  for (auto &[name, data] : files)
    {
      check_canceled (stop);
      _name (name);
      auto bytes = data.bytes ();
      if (!g_file_set_contents ((tmp.dir / name).c_str (),
                                reinterpret_cast<const char *> (bytes.data ()),
                                gssize (bytes.size ()), nullptr))
        throw std::runtime_error (_ ("cannot install model"));
      m.files.emplace (name, asset_reference{ target / name, data.id () });
      record << name << ' ' << digest (data.id ()) << '\n';
    }
  if (!(m.task == "mask" ? m.available ("encoder") && m.available ("decoder")
        : m.task == "upscale"
            ? m.available ("model_x2") || m.available ("model_x4")
        : m.task == "rawdenoise"
            ? m.available ("model_bayer") || m.available ("model_linear")
                  || m.available ("model_xtrans")
            : m.available ("model")))
    throw std::invalid_argument (_ ("missing ONNX model"));
  if (!g_file_set_contents ((tmp.dir / receipt).c_str (),
                            record.str ().c_str (), -1, nullptr))
    throw std::runtime_error (_ ("cannot write model installation record"));
  const bool update = fs::exists (fs::symlink_status (target));
  if (update)
    _owned (target, _installed (target));
  check_canceled (stop);
  if (renameat2 (AT_FDCWD, tmp.dir.c_str (), AT_FDCWD, target.c_str (),
                 update ? RENAME_EXCHANGE : RENAME_NOREPLACE))
    throw std::system_error (errno, std::generic_category ());
  return m;
}

asset_pack
_unpack (const pinned_asset &data, std::stop_token stop)
{
#ifdef DT_AI_ARCHIVES
  std::unique_ptr<archive, decltype (&archive_read_free)> pack (
      archive_read_new (), archive_read_free);
  archive_read_support_format_zip (pack.get ());
  const auto bytes = data.bytes ();
  if (archive_read_open_memory (pack.get (), bytes.data (), bytes.size ())
      != ARCHIVE_OK)
    throw std::invalid_argument (_ ("cannot open model package"));
  archive_entry *entry = nullptr;
  std::size_t remaining = limit;
  asset_pack files;
  std::optional<fs::path> prefix;
  for (;;)
    {
      check_canceled (stop);
      int status = archive_read_next_header (pack.get (), &entry);
      if (status == ARCHIVE_EOF)
        break;
      if (status != ARCHIVE_OK || !archive_entry_pathname (entry))
        throw std::invalid_argument (_ ("invalid model package"));
      if (archive_entry_filetype (entry) == AE_IFDIR)
        continue;
      fs::path path = archive_entry_pathname (entry);
      if (!prefix)
        prefix = path.parent_path ();
      if (!prefix->empty ())
        _name (prefix->string ());
      auto name = path.filename ().string ();
      _name (name);
      auto n = archive_entry_size (entry);
      if (path.parent_path () != *prefix
          || archive_entry_filetype (entry) != AE_IFREG || n < 0
          || std::size_t (n) > remaining || files.size () >= 128
          || files.contains (name))
        throw std::invalid_argument (_ ("invalid model package entry"));
      remaining -= std::size_t (n);
      std::vector<std::uint8_t> contents (std::size_t (n), 0);
      if (archive_read_data (pack.get (), contents.data (), contents.size ())
          != n)
        throw std::invalid_argument (_ ("truncated model package"));
      files.try_emplace (name, contents);
    }
  return files;
#else
  (void)data;
  (void)stop;
  throw std::runtime_error (_ ("model archive support not built"));
#endif
}

void
_repo (const std::string &name)
{
  const auto slash = name.find ('/');
  if (slash == name.npos)
    throw std::invalid_argument (
        _ ("expected a repository in owner/repo form"));
  _name (name.substr (0, slash));
  _name (name.substr (slash + 1));
}
std::string
_url (const std::string &repo, const std::string &tag)
{
  _repo (repo);
  _name (tag);
  return "https://github.com/" + repo + "/releases/download/" + tag + "/";
}
inference_provider
_provider (const runtime &engine, const std::string &name, int device)
{
  auto providers = engine.providers ();
  for (const auto &provider : providers)
    if ((name == "auto"
         || !g_ascii_strcasecmp (name.c_str (), provider.name.c_str ()))
        && device == provider.device)
      return provider;
  throw std::runtime_error (_ ("ONNX Runtime provider unavailable"));
}
}

bool
archives_available ()
{
#ifdef DT_AI_ARCHIVES
  return true;
#else
  return false;
#endif
}

std::string
digest (asset_id id)
{
  std::string value;
  for (auto byte : id.bytes)
    value += std::format ("{:02x}", byte);
  return value;
}

raw_variant
model::variant (const std::string &stem) const
{
  const auto it = raw.find (stem);
  if (it == raw.end () || !it->second.tile)
    throw std::invalid_argument (_ ("missing input sizes in raw model"));
  return it->second;
}

bool
model::available (std::string_view stem) const
{
  return files.contains (std::string (stem) + ".onnx");
}

std::vector<model>
installed (const fs::path &folder)
{
  std::vector<model> items;
  if (fs::exists (folder))
    for (const auto &dir : fs::directory_iterator (folder))
      if (!dir.path ().filename ().string ().starts_with ('.')
          && fs::is_regular_file (dir.path () / receipt))
        items.push_back (_installed (dir.path ()));
  std::ranges::sort (items, {}, &model::id);
  return items;
}

model
active_model (const preferences &settings, const std::string &task)
{
  if (!settings.enabled)
    throw std::runtime_error (_ ("enable AI features in preferences"));
  if (!inference_available ())
    throw std::runtime_error (_ ("ONNX Runtime support not built"));
  auto chosen = settings.active.find (task);
  for (auto &m : installed (settings.folder))
    if (m.task == task
        && (chosen == settings.active.end () || chosen->second.empty ()
            || chosen->second == m.id))
      return std::move (m);
  throw std::runtime_error (
      _ ("install and select an AI model in preferences"));
}

void
verify (const model &m)
{
  for (auto &[name, file] : m.files)
    bind_asset (file);
}

void
remove (const model &m)
{
  auto folder = m.files.at ("config.json").path.parent_path ();
  auto current = _installed (folder);
  if (current.id != m.id
      || current.files.at ("config.json").expected
             != m.files.at ("config.json").expected)
    throw std::invalid_argument (_ ("model changed since selection"));
  _owned (folder, current);
  staging tmp (folder.parent_path ());
  fs::rename (folder, tmp.dir);
}

model
install (const fs::path &root, const fs::path &source, std::stop_token stop)
{
  check_canceled (stop);
  if (source.filename () != "config.json" && !fs::is_directory (source))
    return _install (root, _unpack (_read (source), stop), source.string (),
                     stop);
  auto dir = fs::is_directory (source) ? source : source.parent_path ();
  asset_pack files;
  for (auto &file : fs::directory_iterator (dir))
    {
      auto name = file.path ().filename ().string ();
      if (name == "config.json" || name.ends_with (".onnx")
          || name.ends_with (".data"))
        {
          check_canceled (stop);
          files.try_emplace (name, _read (file.path ()));
        }
    }
  return _install (root, files, dir.string (), stop);
}

pinned_asset
download (const std::string &url, std::stop_token stop)
{
  check_canceled (stop);
  std::unique_ptr<CURL, decltype (&curl_easy_cleanup)> easy (
      curl_easy_init (), curl_easy_cleanup);
  if (!easy)
    throw std::runtime_error (_ ("cannot initialize model download"));
  struct buffer
  {
    std::vector<std::uint8_t> data;
    std::stop_token stop;
  };
  buffer response{ {}, stop };
  auto write = +[] (char *p, std::size_t size, std::size_t count,
                    void *user) noexcept -> std::size_t
    {
      auto &b = *static_cast<buffer *> (user);
      if (b.stop.stop_requested () || !size
          || count > (limit - b.data.size ()) / size)
        return 0;
      try
        {
          b.data.insert (b.data.end (), p, p + count * size);
          return size * count;
        }
      catch (...)
        {
          return 0;
        }
    };
  auto set = [&] (CURLoption opt, auto value)
    {
      if (curl_easy_setopt (easy.get (), opt, value) != CURLE_OK)
        throw std::runtime_error (_ ("cannot configure model download"));
    };
  set (CURLOPT_URL, url.c_str ());
  set (CURLOPT_WRITEFUNCTION, write);
  set (CURLOPT_WRITEDATA, &response);
  set (CURLOPT_FOLLOWLOCATION, 1L);
  set (CURLOPT_MAXREDIRS, 4L);
  set (CURLOPT_FAILONERROR, 1L);
  set (CURLOPT_CONNECTTIMEOUT, 5L);
  set (CURLOPT_TIMEOUT, 300L);
  set (CURLOPT_NOSIGNAL, 1L);
#if LIBCURL_VERSION_NUM >= 0x075500
  set (CURLOPT_PROTOCOLS_STR, "https");
  set (CURLOPT_REDIR_PROTOCOLS_STR, "https");
#else
  set (CURLOPT_PROTOCOLS, long (CURLPROTO_HTTPS));
  set (CURLOPT_REDIR_PROTOCOLS, long (CURLPROTO_HTTPS));
#endif
  auto result = curl_easy_perform (easy.get ());
  check_canceled (stop);
  if (result != CURLE_OK)
    throw std::runtime_error (curl_easy_strerror (result));
  return pinned_asset (response.data);
}

std::vector<release>
check_updates (const std::string &repo, const fetch &read,
               std::stop_token stop)
{
  _repo (repo);
  check_canceled (stop);
  auto index = _description (read ("https://raw.githubusercontent.com/" + repo
                                       + "/HEAD/releases-index.json",
                                   stop));
  auto *root = _object (json_parser_get_root (index.get ()));
  auto *available
      = _object (json_object_get_member (root, "compatible_releases"));
  // compatible release series of the pinned color-management-export build
  auto tag = _text (available, "5.7.0");
  auto versions
      = _description (read (_url (repo, tag) + "versions.json", stop));
  auto *items = _object (json_object_get_member (
      _object (json_parser_get_root (versions.get ())), "models"));
  std::vector<release> result;
  JsonObjectIter iter;
  json_object_iter_init (&iter, items);
  const char *key;
  JsonNode *value;
  while (json_object_iter_next (&iter, &key, &value))
    {
      _name (key);
      auto *card = _object (value);
      auto hash = _text (card, "sha256");
      if (!hash.starts_with ("sha256:"))
        continue;
      result.push_back ({ key, _text (card, "name", key),
                          _text (card, "version"), _text (card, "task"),
                          _text (card, "license", _ ("license unknown")), repo,
                          tag, _digest (hash.substr (7)) });
    }
  return result;
}
model
install (const fs::path &folder, const release &item, const fetch &read,
         std::stop_token stop)
{
  check_canceled (stop);
  _name (item.id);
  auto bytes
      = read (_url (item.repository, item.tag) + item.id + ".dtmodel", stop);
  if (bytes.id () != item.digest)
    throw std::invalid_argument (_ ("model checksum mismatch"));
  return _install (folder, _unpack (bytes, stop), item.repository, stop,
                   &item);
}

inference::inference (const preferences &settings, const std::string &task)
    : package (active_model (settings, task)), engine (settings.library),
      provider (_provider (engine, settings.provider,
                           settings.provider == "CUDA"  ? settings.cuda
                           : settings.provider == "DML" ? settings.dml
                           : settings.provider == "MIGraphX"
                               ? settings.migraphx
                               : 0))
{
}

session
inference::open (const std::string &stem, bool cpu) const
{
  if (!package.available (stem))
    throw std::invalid_argument (
        _ ("selected model does not support this task"));
  asset_manifest files;
  for (auto &[name, file] : package.files)
    if (name.ends_with (".data"))
      files.emplace (name, file);
  return engine.load (
      bind_model (package.files.at (stem + ".onnx"),
                  cpu ? _provider (engine, "CPU", 0) : provider,
                  engine.providers (), files),
      { .level = cpu ? optimization::none : optimization::full });
}
}
