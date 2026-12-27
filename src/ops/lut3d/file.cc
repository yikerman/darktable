/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "settings.h"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <png.h>
#include <stdexcept>
#include <vector>
#ifdef DT_GMIC
#include <gmic.h>
#endif

namespace dt::ops
{
namespace
{
// version 1 is little-endian binary32, RGB triples, red changes fastest
constexpr std::array<std::uint8_t, 4> header{ 'L', 'U', 'T', 1 };

void
_endian (std::span<float> values)
{
  if constexpr (std::endian::native == std::endian::big)
    for (auto &v : values)
      v = std::bit_cast<float> (
          std::byteswap (std::bit_cast<std::uint32_t> (v)));
}

bool
_sample (float value)
{
  return std::abs (value) <= 1e9f;
}

lut3d_table
_pack (int level, std::vector<float> values)
{
  if (!std::ranges::all_of (values, _sample))
    throw std::invalid_argument ("invalid LUT sample");
  const auto warnings = std::ranges::count_if (values, [] (float v)
                                                 { return v < 0 || v > 1; });
  _endian (values);
  std::vector<std::uint8_t> bytes (header.size ()
                                   + values.size () * sizeof (float));
  std::ranges::copy (header, bytes.begin ());
  std::memcpy (bytes.data () + header.size (), values.data (),
               values.size () * sizeof (float));
  return { level, pinned_asset (bytes), int (warnings) };
}

struct png_data
{
  png_structp png = png_create_read_struct (PNG_LIBPNG_VER_STRING, nullptr,
                                            nullptr, nullptr);
  png_infop info = png ? png_create_info_struct (png) : nullptr;

  ~png_data () { png_destroy_read_struct (&png, &info, nullptr); }

  void
  read (std::FILE *file)
  {
    if (!info)
      throw std::bad_alloc ();
    if (setjmp (png_jmpbuf (png)))
      throw std::invalid_argument ("invalid hald CLUT");
    png_set_user_limits (png, 4096, 4096);
    png_init_io (png, file);
    // these are table entries, independent of image orientation and profile
    png_read_png (png, info,
                  PNG_TRANSFORM_STRIP_ALPHA | PNG_TRANSFORM_EXPAND
                      | PNG_TRANSFORM_GRAY_TO_RGB,
                  nullptr);
  }
};

lut3d_table
_hald (const std::filesystem::path &path)
{
  const std::unique_ptr<std::FILE, int (*) (std::FILE *)> file (
      std::fopen (path.c_str (), "rb"), std::fclose);
  if (!file)
    throw std::invalid_argument ("cannot open hald CLUT");
  png_data image;
  image.read (file.get ());
  const auto width = png_get_image_width (image.png, image.info);
  unsigned n = 2;
  while (n * n * n < width)
    ++n;
  if (n * n * n != width
      || png_get_image_height (image.png, image.info) != width
      || png_get_channels (image.png, image.info) != 3)
    throw std::invalid_argument ("invalid hald CLUT dimensions");
  const bool wide = png_get_bit_depth (image.png, image.info) == 16;
  const auto rows = png_get_rows (image.png, image.info);
  std::vector<float> values;
  values.reserve (3 * width * width);
  for (unsigned y = 0; y < width; ++y)
    {
      const auto row = rows[y];
      for (unsigned i = 0; i < width * 3; ++i)
        values.push_back (wide ? png_get_uint_16 (row + 2 * i) / 65535.f
                               : row[i] / 255.f);
    }
  return _pack (int (n * n), std::move (values));
}

void
_number (std::string_view token, auto &value)
{
  if (token.starts_with ('+'))
    token.remove_prefix (1);
  const auto end = token.data () + token.size ();
  const auto result = std::from_chars (token.data (), end, value);
  if (result.ec != std::errc{} || result.ptr != end)
    throw std::invalid_argument ("invalid LUT number");
}

lut3d_table
_text (const std::filesystem::path &path, bool shaper)
{
  std::ifstream input (path);
  std::vector<float> values;
  std::vector<std::string_view> tokens;
  int level = 0, count = 0, maximum = 0;
  for (std::string line; std::getline (input, line);)
    {
      tokens.clear ();
      auto rest = std::string_view (line).substr (0, line.find ('#'));
      while (!rest.empty ())
        {
          constexpr auto spaces = " \t\r";
          const auto start = rest.find_first_not_of (spaces);
          if (start == rest.npos)
            break;
          rest.remove_prefix (start);
          const auto word = rest.substr (0, rest.find_first_of (spaces));
          if (tokens.size () == 256)
            throw std::invalid_argument ("invalid LUT line");
          tokens.push_back (word);
          rest.remove_prefix (word.size ());
        }
      if (tokens.empty ())
        continue;
      const auto key = tokens.front ();
      if (!level && shaper)
        {
          if (tokens.size () < 4 || key == "Mesh" || key == "3DMESH")
            continue;
          if (tokens.size () > 256)
            throw std::invalid_argument ("invalid 3dl size");
          int previous = -1;
          for (auto token : tokens)
            {
              int v;
              _number (token, v);
              if (v <= previous)
                throw std::invalid_argument ("invalid 3dl shaper");
              previous = v;
            }
          if (previous < 128)
            throw std::invalid_argument ("invalid 3dl shaper range");
          level = int (tokens.size ());
        }
      else if (!shaper && !level && key == "LUT_3D_SIZE"
               && tokens.size () == 2)
        {
          _number (tokens[1], level);
          if (level < 2 || level > 256)
            throw std::invalid_argument ("invalid cube size");
        }
      else if (!shaper && key == "TITLE")
        continue;
      else if (!shaper
               && ((tokens.size () == 4
                    && (key == "DOMAIN_MIN" || key == "DOMAIN_MAX"))
                   || (tokens.size () == 3 && key == "LUT_3D_INPUT_RANGE")))
        {
          for (std::size_t j = 1; j < tokens.size (); ++j)
            {
              float value;
              _number (tokens[j], value);
              if (value
                  != float (key == "DOMAIN_MAX"
                            || (key == "LUT_3D_INPUT_RANGE" && j == 2)))
                throw std::invalid_argument ("unsupported LUT domain");
            }
          continue;
        }
      else if (shaper && (key == "LUT8" || key == "gamma"))
        continue;
      else
        {
          if (tokens.size () != 3 || count * 3 >= int (values.size ()))
            throw std::invalid_argument ("invalid LUT row");
          // 3dl files change blue first
          const int index = shaper ? count / (level * level)
                                         + count / level % level * level
                                         + count % level * level * level
                                   : count;
          for (int i = 0; i < 3; ++i)
            {
              auto &v = values[3 * index + i];
              if (shaper)
                {
                  int code;
                  _number (tokens[i], code);
                  if (code < 0 || code > 65535)
                    throw std::invalid_argument ("invalid 3dl code");
                  maximum = std::max (maximum, code);
                  v = float (code);
                }
              else
                _number (tokens[i], v);
            }
          ++count;
          continue;
        }
      values.resize (3 * level * level * level);
    }
  if (!input.eof () || !count || 3 * count != int (values.size ()))
    throw std::invalid_argument ("incomplete LUT");
  if (shaper)
    {
      const auto limit = std::bit_ceil (unsigned (maximum));
      if (limit < 128)
        throw std::invalid_argument ("invalid 3dl bit depth");
      for (auto &v : values)
        v = std::min (1.f, v / float (limit - 1));
    }
  return _pack (level, std::move (values));
}

#ifdef DT_GMIC
lut3d_table
_archive (const std::filesystem::path &path, std::string_view wanted)
try
  {
    const auto file = pinned_asset::read (path);
    if (!file || file->bytes ().empty ()
        || file->bytes ().size () > INT_MAX / sizeof (float))
      throw std::invalid_argument ("invalid compressed LUT");
    const auto bytes = file->bytes ();
    gmic interpreter;
    interpreter.verbosity = -1;
    gmic_list<float> images;
    gmic_list<char> names;
    // never interpolate a filename or a LUT name into the command language
    images.assign (1);
    images[0].assign (unsigned (bytes.size ()));
    std::ranges::copy (bytes, images[0]._data);
    interpreter.run ("-unserialize", images, names);
    if (!images._width || images._width != names._width)
      throw std::invalid_argument ("invalid LUT collection");
    std::vector<std::string> entries;
    unsigned selected = 0;
    for (unsigned i = 0; i < names._width; ++i)
      {
        const auto &name = names[i];
        if (!name._width || !name._data[0] || name._data[name._width - 1])
          throw std::invalid_argument ("invalid LUT name");
        entries.emplace_back (name._data);
        if (wanted == entries.back ())
          selected = i;
      }

    const auto &points = images[selected];
    const unsigned n = points._height;
    if (!n || n > 2048 || points._width != 1 || points._depth != 1
        || (points._spectrum != 4 && points._spectrum != 6))
      throw std::invalid_argument ("invalid compressed LUT dimensions");
    gmic_list<float> decoded;
    decoded.assign (1);
    auto &keys = decoded[0].assign (1, n, 1, 6);
    for (unsigned c = 0; c < 6; ++c)
      for (unsigned i = 0; i < n; ++i)
        {
          const float v = points (0, i, 0, std::min (c, points._spectrum - 1));
          if (!(v >= 0 && v <= 255))
            throw std::invalid_argument ("invalid LUT keypoint");
          keys (0, i, 0, c) = float (int (v));
        }
    names.assign (0);
    interpreter.run (
        "-decompress_clut 48,48,48 -cut 0,255 -div 255 -permute cxyz", decoded,
        names);
    constexpr int level = 48;
    if (decoded._width != 1 || decoded[0]._width != 3
        || decoded[0]._height != level || decoded[0]._depth != level
        || decoded[0]._spectrum != level)
      throw std::invalid_argument ("invalid decompressed LUT");
    const auto *data = decoded[0]._data;
    auto result = _pack (level, { data, data + 3 * level * level * level });
    result.name = entries[selected];
    result.names = std::move (entries);
    return result;
  }
catch (const gmic_exception &)
  {
    throw std::invalid_argument ("cannot decompress LUT");
  }
#endif

std::string
_suffix (const std::filesystem::path &path)
{
  auto suffix = path.extension ().string ();
  for (auto &c : suffix)
    if (c >= 'A' && c <= 'Z')
      c += 'a' - 'A';
  return suffix;
}
}

bool
lut3d_gmic ()
{
#ifdef DT_GMIC
  return true;
#else
  return false;
#endif
}

bool
lut3d_supported (const std::filesystem::path &path)
{
  const auto ext = _suffix (path);
  return ext == ".cube" || ext == ".3dl" || ext == ".png"
         || (ext == ".gmz" && lut3d_gmic ());
}

lut3d_table
read_lut3d (const std::filesystem::path &path,
            [[maybe_unused]] std::string_view wanted)
{
  const auto suffix = _suffix (path);
  if (suffix == ".gmz")
    {
#ifdef DT_GMIC
      return _archive (path, wanted);
#else
      throw std::invalid_argument ("compressed LUTs require G'MIC");
#endif
    }
  if (suffix == ".png")
    return _hald (path);
  if (suffix == ".cube" || suffix == ".3dl")
    return _text (path, suffix == ".3dl");
  throw std::invalid_argument ("unsupported LUT format");
}

void
unpack_lut3d (const pinned_asset &asset, std::span<float> values)
{
  const auto bytes = asset.bytes ();
  if (bytes.size () != header.size () + values.size_bytes ()
      || !std::ranges::starts_with (bytes, header))
    throw std::invalid_argument ("invalid LUT asset");
  std::memcpy (values.data (), bytes.data () + header.size (),
               values.size_bytes ());
  _endian (values);
  if (!std::ranges::all_of (values, _sample))
    throw std::invalid_argument ("invalid LUT samples");
}
}
