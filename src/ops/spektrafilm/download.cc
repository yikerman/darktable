/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/spektrafilm/json.h"
#include "ops/spektrafilm/pack.h"
#include <algorithm>
#include <charconv>
#include <curl/curl.h>
#include <format>
#include <fstream>
#include <set>

namespace dt::ops::film
{
namespace
{
constexpr size_t max_file = 64u << 20;
constexpr size_t max_total = 256u << 20;
struct transfer
{
  std::stop_token stop;
  std::vector<uint8_t> data{};
  size_t limit;
  static size_t
  receive (char *ptr, size_t size, size_t n, void *closure) noexcept
  {
    auto &self = *static_cast<transfer *> (closure);
    if (size != 1 || self.stop.stop_requested ()
        || n > self.limit - self.data.size ())
      return 0;
    try
      {
        self.data.insert (self.data.end (), ptr, ptr + n);
        return n;
      }
    catch (...)
      {
        return 0;
      }
  }
  static int
  progress (void *closure, curl_off_t, curl_off_t, curl_off_t,
            curl_off_t) noexcept
  {
    return static_cast<transfer *> (closure)->stop.stop_requested ();
  }
};
bool
valid_path (std::string_view path)
{
  return !path.empty () && path.size () <= 255 && path.front () != '/'
         && path.front () != '.' && path.back () != '/'
         && !path.contains ("..")
         && std::ranges::all_of (path,
                                 [] (char c)
                                   {
                                     return g_ascii_isalnum (c) || c == '/'
                                            || c == '.' || c == '_'
                                            || c == '-';
                                   });
}
unsigned
hash (const std::string &value)
{
  unsigned n = 0;
  if (value.size () != 8
      || std::from_chars (value.data (), value.data () + 8, n, 16).ptr
             != value.data () + 8
      || !n)
    throw std::invalid_argument ("invalid film data identity");
  return n;
}
}
std::vector<uint8_t>
download (const std::string &repository, const std::string &ref,
          const std::string &path, std::stop_token stop)
{
  if (!valid_path (repository) || std::ranges::count (repository, '/') != 1
      || !valid_path (ref) || !valid_path (path))
    throw std::invalid_argument ("invalid spektrafilm repository");
  const auto url = "https://raw.githubusercontent.com/" + repository + "/"
                   + ref + "/" + path;
  transfer state{ stop, {}, path == "manifest.json" ? 4u << 20 : max_file };
  std::unique_ptr<CURL, decltype (&curl_easy_cleanup)> client (
      curl_easy_init (), curl_easy_cleanup);
  auto *handle = client.get ();
  if (!handle)
    throw std::runtime_error ("could not start download");
  curl_easy_setopt (handle, CURLOPT_URL, url.c_str ());
  curl_easy_setopt (handle, CURLOPT_FAILONERROR, 1L);
  curl_easy_setopt (handle, CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt (handle, CURLOPT_CONNECTTIMEOUT, 10L);
  curl_easy_setopt (handle, CURLOPT_TIMEOUT, 600L);
  curl_easy_setopt (handle, CURLOPT_WRITEFUNCTION, transfer::receive);
  curl_easy_setopt (handle, CURLOPT_WRITEDATA, &state);
  curl_easy_setopt (handle, CURLOPT_XFERINFOFUNCTION, transfer::progress);
  curl_easy_setopt (handle, CURLOPT_XFERINFODATA, &state);
  curl_easy_setopt (handle, CURLOPT_NOPROGRESS, 0L);
  auto result = curl_easy_perform (handle);
  if (result != CURLE_OK)
    throw std::runtime_error (curl_easy_strerror (result));
  return std::move (state.data);
}
release
available (bytes manifest)
{
  document doc (manifest);
  auto root = doc.root (), packs = root["packs"];
  if (root["format"].number () != 1)
    throw std::invalid_argument ("unsupported data pack manifest");
  std::optional<json> selected;
  for (unsigned i = 0; i < packs.size (); ++i)
    {
      auto p = packs.at (i);
      double format = p["pack_format"].number ();
      if ((format == 2 || format == 3)
          && (!selected || p["default"].enabled ()))
        selected = p;
    }
  if (!selected)
    throw std::invalid_argument ("no compatible data pack");
  auto pack = *selected, files = pack["files"];
  auto lut = hash (pack["lut_hash"].text ());
  const auto key = pack["pack_hash"].text ();
  release data{ pack["spektrafilm_version"].text (),
                std::format ("{:08x}", key.empty () ? lut : hash (key)),
                pack["base"].text (), lut };
  if (!valid_path (data.base) || !files.size () || files.size () > 512)
    throw std::invalid_argument ("invalid data pack manifest");
  std::set<std::string> names;
  for (unsigned i = 0; i < files.size (); ++i)
    {
      auto f = files.at (i);
      const auto path = f["path"].text ();
      auto digest = f["sha256"].text ();
      if (!valid_path (path) || !names.insert (path).second
          || (path.contains ('/')
              && (!path.starts_with ("profiles/")
                  || std::ranges::count (path, '/') != 1))
          || digest.size () != 64
          || !std::ranges::all_of (digest, [] (char c)
                                     { return g_ascii_isxdigit (c); }))
        throw std::invalid_argument ("invalid data pack entry");
      std::ranges::transform (digest, digest.begin (),
                              [] (char c) { return g_ascii_tolower (c); });
      data.files.push_back ({ path, digest });
    }
  return data;
}
pinned_asset
install (const std::filesystem::path &root, const release &pack,
         const std::function<std::vector<uint8_t> (const std::string &)> &read)
{
  namespace fs = std::filesystem;
  struct staging
  {
    fs::path path;
    ~staging ()
    {
      std::error_code ignored;
      fs::remove_all (path, ignored);
    }
  };
  auto parent = root / "packs";
  fs::create_directories (parent);
  auto name = (parent / ".incoming-XXXXXX").string ();
  if (!g_mkdtemp (name.data ()))
    throw std::runtime_error ("cannot create data pack directory");
  staging incoming{ name };
  fs::create_directory (incoming.path / "profiles");
  size_t total = 0;
  for (const auto &f : pack.files)
    {
      auto data = read (pack.base + "/" + f.path);
      if (data.size () > max_file || (total += data.size ()) > max_total)
        throw std::invalid_argument ("data pack exceeds size limit");
      std::unique_ptr<char, decltype (&g_free)> actual (
          g_compute_checksum_for_data (G_CHECKSUM_SHA256, data.data (),
                                       data.size ()),
          g_free);
      if (f.digest != actual.get ())
        throw std::invalid_argument ("a downloaded file failed its checksum");
      std::ofstream out (incoming.path / f.path, std::ios::binary);
      out.write (std::bit_cast<const char *> (data.data ()),
                 std::streamsize (data.size ()));
      out.close ();
      if (!out)
        throw std::runtime_error ("cannot write film data");
    }
  auto asset = pin (incoming.path, true);
  const auto data = inspect (unpack (asset));
  if (pack.lut != data.tables.front ().hash
      || pack.id
             != std::format ("{:08x}",
                             data.hash.empty () ? pack.lut : hash (data.hash)))
    throw std::invalid_argument ("film data disagrees with its manifest");
  if (!(std::ofstream (incoming.path / ".published") << pack.id))
    throw std::runtime_error ("could not publish film data");
  const auto target = parent / pack.id;
  if (fs::exists (target))
    {
      if (pin (target, true) != asset)
        throw std::runtime_error (
            "different film data installed with that identity");
    }
  else
    fs::rename (incoming.path, target);
  return asset;
}
}
