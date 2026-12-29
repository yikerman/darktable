/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/spektrafilm/pack.h"
#include "ops/spektrafilm/json.h"
#include <algorithm>
#include <cstring>
#include <format>
#include <fstream>
#include <ranges>

namespace dt::ops
{
namespace film
{
namespace fs = std::filesystem;
namespace
{
constexpr unsigned file_limit = 64u << 20;
constexpr unsigned pack_limit = 256u << 20;
unsigned
word (bytes &data)
{
  if (data.size () < 4)
    throw std::invalid_argument ("truncated film data");
  unsigned n;
  std::memcpy (&n, data.data (), 4);
  data = data.subspan (4);
  return GUINT32_FROM_LE (n);
}
bytes
take (bytes &data)
{
  const auto n = word (data);
  if (n > data.size () || n > file_limit)
    throw std::invalid_argument ("incorrect film data length");
  auto field = data.first (n);
  data = data.subspan (n);
  return field;
}
table
read_table (json entry, const auto &source, bool legacy)
{
  table t{};
  t.id = legacy ? "hanatos2025" : entry["identifier"].text ();
  t.file = legacy ? "spectra_lut.f32" : entry["file"].text ();
  t.scene_illuminant = entry["scene_illuminant"].text ();
  t.reflectance = entry["kind"].text () == "reflectance";
  if (t.id.empty () || t.file.empty ()
      || (!legacy && entry["kind"].text () != "irradiance" && !t.reflectance)
      || (t.reflectance && t.scene_illuminant.empty ()))
    throw std::invalid_argument ("invalid spectral table declaration");
  if (fs::path (t.file).has_parent_path () || t.file == "." || t.file == "..")
    throw std::invalid_argument ("invalid spectral table name");
  const auto [header, length] = source (t.file);
  bytes data = header;
  const auto full = data.size ();
  if (word (data) != 0x32534653 || word (data) != 2)
    throw std::invalid_argument ("invalid spectral table version");
  const auto n = word (data);
  if (n < 2 || n > 4096 || word (data) != n || word (data) != 81)
    throw std::invalid_argument ("invalid spectral table grid");
  t.tc_n = int (n);
  const auto half = word (data);
  t.hash = word (data);
  if (half > 1 || take (data).size () > 255
      || length - (full - data.size ())
             != size_t (n) * n * 81 * (half ? 2 : 4))
    throw std::invalid_argument ("incorrect spectral table length");
  t.half = half == 1;
  t.offset = full - data.size ();
  return t;
}
std::vector<table>
read_tables (json root, const auto &source)
{
  std::vector<table> tables;
  const auto version = root["pack_format"].number ();
  if (version != 2 && version != 3)
    throw std::invalid_argument ("unsupported spektrafilm pack format");
  if (root["wavelengths"].size () != 81 || root["log_exposure"].size () != 256
      || root["cmfs"].size () != 81)
    throw std::invalid_argument ("invalid spectral grid");
  if (version == 2)
    tables.push_back (read_table (json{}, source, true));
  else
    {
      const auto entries = root["spectral_upsampling"];
      if (!entries.size () || entries.size () > 8)
        throw std::invalid_argument ("invalid spectral table count");
      std::optional<unsigned> selected;
      for (unsigned i = 0; i < entries.size (); ++i)
        {
          const auto e = entries.at (i);
          tables.push_back (read_table (e, source, false));
          if (e["default"].enabled ())
            selected = i;
        }
      if (!selected)
        throw std::invalid_argument ("missing default spectral table");
      std::swap (tables[0], tables[*selected]);
    }
  return tables;
}
}
file_map
unpack (const pinned_asset &asset)
{
  auto data = asset.bytes ();
  if (!valid (data) || data.size () > pack_limit)
    throw std::invalid_argument ("invalid spektrafilm asset");
  data = data.subspan (5);
  file_map files;
  while (!data.empty ())
    {
      const auto key = take (data);
      if (key.empty () || key.size () > 512 || files.size () >= 512
          || !files
                  .emplace (std::string (key.begin (), key.end ()),
                            take (data))
                  .second)
        throw std::invalid_argument ("invalid spektrafilm archive");
    }
  return files;
}
inventory
inspect (const file_map &files)
{
  document doc (files.at ("pack.json"));
  auto root = doc.root ();
  inventory index;
  index.version = root["spektrafilm_version"].text ();
  index.hash = root["pack_hash"].text ();
  index.tables = read_tables (root,
                              [&] (const std::string &file)
                                {
                                  auto data = files.at (file);
                                  return std::pair{ data, data.size () };
                                });
  for (const auto &[name, data] : files)
    {
      if (!name.starts_with ("profiles/") || !name.ends_with (".json"))
        continue;
      document profile (data);
      auto info = profile.root ()["info"];
      stock item{ info["stock"].text (),
                  info["name"].text (),
                  name,
                  info["target_print"].text (),
                  info["stage"].text () == "printing",
                  info["type"].text () == "positive",
                  info["channel_model"].text () == "bw" };
      if (item.id.empty ()
          || (!item.paper && info["stage"].text () != "filming"))
        continue;
      if (item.name.empty ())
        item.name = item.id;
      for (auto filler :
           { " Professional", " Negative Film", " Reversal Film" })
        if (auto pos = item.name.find (filler); pos != std::string::npos)
          item.name.erase (pos, std::strlen (filler));
      const auto times = profile.root ()["data"]["development_time"];
      for (unsigned i = 0; i < std::min (8u, times.size ()); ++i)
        {
          const double t = times.at (i).number ();
          if (!(t >= 0 && t <= 15))
            throw std::invalid_argument ("invalid development time");
          item.times.push_back (float (t));
        }
      const auto dc = root["film_render_defaults"][item.id]["dir_couplers"];
      item.spread
          = float (std::clamp (dc["diffusion_size_um"].number (20), 0., 60.));
      item.tail
          = float (std::clamp (dc["diffusion_tail_um"].number (0), 0., 400.));
      item.weight = float (
          std::clamp (dc["diffusion_tail_weight"].number (0), 0., 1.));
      if (!item.tail || !item.weight)
        item.tail = item.weight = 0;
      index.stocks.push_back (std::move (item));
    }
  std::ranges::sort (
      index.stocks, [] (const auto &a, const auto &b)
        { return strverscmp (a.name.c_str (), b.name.c_str ()) < 0; });
  if (std::ranges::all_of (index.stocks, &stock::paper))
    throw std::invalid_argument ("data pack contains no film");
  return index;
}
const stock &
inventory::negative (const spektrafilm_settings &p) const
{
  return *std::ranges::min_element (stocks, {},
                                    [&] (const stock &s)
                                      {
                                        if (s.paper)
                                          return 7;
                                        if (s.id == p.film)
                                          return 0;
                                        const bool gold
                                            = s.id == "kodak_gold_200";
                                        if (s.positive == p.scan_film)
                                          return gold ? 1 : s.bw ? 3 : 2;
                                        return gold ? 4 : 5;
                                      });
}
const stock *
inventory::paper (const spektrafilm_settings &p) const
{
  const auto &selected = negative (p);
  const auto it
      = std::ranges::min_element (stocks, {},
                                  [&] (const stock &s)
                                    {
                                      return !s.paper                  ? 4
                                             : s.id == p.paper         ? 0
                                             : s.id == selected.target ? 1
                                             : s.bw == selected.bw     ? 2
                                                                       : 3;
                                    });
  return it->paper ? &*it : nullptr;
}
const table &
inventory::method (const spektrafilm_settings &p) const
{
  auto it = std::ranges::find (tables, p.upsampling, &table::id);
  return it == tables.end () ? tables.front () : *it;
}
pinned_asset
pin (const fs::path &directory, bool published)
{
  std::vector<std::uint8_t> archive (signature.size () + 1);
  std::ranges::copy (signature, archive.begin ());
  archive.back () = published;
  auto append_size = [&] (size_t n)
    {
      if (n > file_limit || archive.size () + 4 + n > pack_limit)
        throw std::length_error ("film data exceeds size limit");
      for (unsigned i = 0; i < 32; i += 8)
        archive.push_back (std::uint8_t (n >> i));
    };
  std::vector<fs::path> files{ "pack.json" };
  if (!fs::is_regular_file (fs::symlink_status (directory / "pack.json"))
      || fs::file_size (directory / "pack.json") > file_limit)
    throw std::invalid_argument ("invalid pack.json");
  const auto meta = pinned_asset::read (directory / "pack.json");
  if (!meta)
    throw std::invalid_argument ("missing pack.json");
  document doc (meta->bytes ());
  auto entries = doc.root ()["spectral_upsampling"];
  if (doc.root ()["pack_format"].number () == 2)
    files.emplace_back ("spectra_lut.f32");
  else
    for (unsigned i = 0; i < entries.size (); ++i)
      {
        auto name = entries.at (i)["file"].text ();
        if (name.empty () || name == "." || name == ".."
            || fs::path (name).has_parent_path ())
          throw std::invalid_argument ("invalid spectral table name");
        files.emplace_back (name);
      }
  for (auto &file : fs::directory_iterator (directory / "profiles"))
    if (file.path ().extension () == ".json")
      files.push_back (fs::path ("profiles") / file.path ().filename ());
  std::ranges::sort (files);
  for (const auto &path : files)
    {
      auto file = directory / path;
      if (!fs::is_regular_file (fs::symlink_status (file)))
        throw std::invalid_argument ("invalid film data file");
      auto key = path.generic_string ();
      append_size (key.size ());
      archive.insert (archive.end (), key.begin (), key.end ());
      const auto n = fs::file_size (file);
      append_size (n);
      const size_t start = archive.size ();
      archive.resize (start + n);
      std::ifstream input (file, std::ios::binary);
      if (!input.read (std::bit_cast<char *> (archive.data () + start),
                       std::streamsize (n)))
        throw std::invalid_argument ("could not read film data");
    }
  pinned_asset asset (archive);
  inspect (unpack (asset));
  return asset;
}

namespace
{
struct location
{
  fs::path directory;
  bool published = false, preferred = false;
  std::vector<table> tables;
};
std::vector<location>
locations (const fs::path &root, const std::string &preferred)
{
  std::vector<location> out;
  auto add = [&] (const fs::path &dir, bool manual)
    {
      const auto path = dir / "pack.json";
      if (!fs::is_regular_file (path) || fs::file_size (path) > file_limit)
        return;
      const auto meta = pinned_asset::read (path);
      if (!meta)
        return;
      document doc (meta->bytes ());
      auto tables = read_tables (
          doc.root (),
          [&] (const std::string &name)
            {
              auto file = dir / name;
              if (!fs::is_regular_file (fs::symlink_status (file)))
                throw std::invalid_argument ("missing spectral table");
              const auto n = fs::file_size (file);
              if (n > file_limit)
                throw std::invalid_argument ("oversized spectral table");
              // SFS2 has eight words and at most 255 bytes of identifier
              std::vector<uint8_t> header (std::min<uintmax_t> (n, 32 + 255));
              if (!std::ifstream (file, std::ios::binary)
                       .read (std::bit_cast<char *> (header.data ()),
                              std::streamsize (header.size ())))
                throw std::invalid_argument (
                    "cannot read spectral table header");
              return std::pair{ std::move (header), n };
            });
      const auto key = doc.root ()["pack_hash"].text (),
                 lut = std::format ("{:08x}", tables.front ().hash);
      const bool selected
          = !preferred.empty () && (preferred == key || preferred == lut);
      const bool published
          = !manual && fs::is_regular_file (dir / ".published");
      if (!manual)
        {
          const auto name = dir.filename ().string ();
          if ((name != key && name != lut) || (!published && !selected))
            return;
        }
      out.push_back ({ dir, published, selected, std::move (tables) });
    };
  if (fs::exists (root / "pack.json"))
    {
      try
        {
          add (root, true);
        }
      catch (const std::invalid_argument &)
        {
        }
    }
  if (fs::exists (root / "packs"))
    {
      std::vector<std::pair<fs::file_time_type, fs::path>> ordered;
      for (const auto &dir : fs::directory_iterator (root / "packs"))
        {
          const auto name = dir.path ().filename ().string ();
          if (name.size () == 8
              && std::ranges::all_of (name, [] (char c)
                                        { return g_ascii_isxdigit (c); })
              && dir.is_directory ())
            ordered.emplace_back (dir.last_write_time (), dir.path ());
        }
      std::ranges::sort (ordered, std::greater{});
      for (auto &[time, dir] : ordered)
        {
          try
            {
              add (dir, false);
            }
          catch (const std::invalid_argument &)
            {
              continue;
            }
        }
    }
  std::ranges::stable_sort (out, std::greater{}, &location::preferred);
  return out;
}
}
std::optional<pinned_asset>
installed (const fs::path &root, const std::string &preferred)
{
  auto all = locations (root, preferred);
  if (all.empty ())
    return {};
  const auto &first = all.front ();
  return pin (first.directory, first.published);
}
fs::path
directory ()
{
  return fs::path (g_get_user_data_dir ()) / "darktable" / "spektrafilm";
}

// a missing or unreadable installation must not block opening the original
std::optional<installation>
default_pack (const std::string &preferred)
{
  try
    {
      auto file = installed (directory (), preferred);
      if (!file)
        return {};
      const auto files = unpack (*file);
      return installation{ *file, can_print (files, inspect (files)) };
    }
  catch (const fs::filesystem_error &)
    {
      return {};
    }
  catch (const std::logic_error &)
    {
      return {};
    }
}

std::vector<method_source>
installed_methods (const fs::path &root, const std::string &preferred)
{
  std::vector<method_source> result;
  for (const auto &pack : locations (root, preferred))
    for (const auto &method : pack.tables)
      if (!std::ranges::contains (result, method.hash, &method_source::hash))
        result.push_back (
            { method.id, method.hash, pack.directory, pack.published });
  return result;
}
}
}
