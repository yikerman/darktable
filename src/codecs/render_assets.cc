/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/render_assets.h"
#include "dt_hl_invalid_coverage_cpu.h"

#include <HalideBuffer.h>
#include <algorithm>
#include <bit>
#include <cstring>
#include <glib.h>
#include <limits>
#include <stdexcept>
#include <utility>
#include <vector>

namespace dt
{
pinned_asset
bind_asset (const asset_reference &ref)
{
  if (ref.path.native ().find ('\0') != std::string::npos
      || !std::filesystem::is_regular_file (ref.path))
    throw std::invalid_argument ("invalid render asset location");
  auto file = pinned_asset::read (ref.path);
  if (!file || file->id () != ref.expected)
    throw std::invalid_argument ("missing or replaced render asset");
  return std::move (*file);
}

asset_pack
bind_pack (const asset_manifest &files)
{
  asset_pack result;
  for (const auto &[name, ref] : files)
    {
      if (name.empty () || name.find ('\0') != name.npos)
        throw std::invalid_argument ("invalid asset slot");
      result.emplace (name, bind_asset (ref));
    }
  return result;
}

bound_text
bind_text (std::string utf8, const asset_reference &font, std::uint32_t face)
{
  if (!g_utf8_validate (utf8.data (), utf8.size (), nullptr))
    throw std::invalid_argument ("invalid UTF-8 text");
  return { std::move (utf8), bind_asset (font), face };
}

bound_model
bind_model (const asset_reference &graph, const inference_provider &expected,
            std::span<const inference_provider> available,
            const asset_manifest &files)
{
  if (expected.name.empty ()
      || !g_ascii_strcasecmp (expected.name.c_str (), "auto")
      || expected.runtime.empty () || expected.device < 0
      || std::ranges::find (available, expected) == available.end ())
    throw std::invalid_argument ("unavailable inference provider");
  return { bind_asset (graph), expected, bind_pack (files) };
}

namespace
{
// the typed payload contains grid metadata and tightly packed rows. only
// visible samples belong to the identity, never allocator or tile padding.
constexpr std::array<char, 8> coverage_tag{ 'd', 't', 'c', 'o',
                                            'v', 'f', '3', '2' };
struct raster_header
{
  std::array<char, 8> tag;
  pixel_rect bounds;
  sample_grid grid;
};
static_assert (std::endian::native == std::endian::little
               && sizeof (raster_header) == 48);
static_assert (sizeof (int) == 4 && sizeof (float) == 4 && sizeof (double) == 8
               && std::numeric_limits<float>::is_iec559
               && std::numeric_limits<double>::is_iec559);

constexpr sample_format coverage_format{ color_model::none,
                                         channel_role::coverage };

static void
_validate_coverage (const image_buffer &plane)
{
  if (plane.format () != coverage_format || plane.raw ()->device_dirty ())
    throw std::invalid_argument ("expected a host coverage plane");
  Halide::Runtime::Buffer<int, 1> invalid (1);
  if (dt_hl_invalid_coverage_cpu (plane.raw (), invalid.raw_buffer ()))
    throw std::runtime_error ("mask validation failed");
  if (invalid (0))
    throw std::invalid_argument ("invalid coverage samples");
}
}

pinned_asset
encode_raster (const image_buffer &coverage)
{
  _validate_coverage (coverage);
  const auto r = coverage.bounds ();
  const raster_header header{ coverage_tag, r, coverage.grid () };
  const auto row = std::size_t (r.width) * sizeof (float);
  std::vector<std::uint8_t> bytes (sizeof (header) + row * r.height);
  std::memcpy (bytes.data (), &header, sizeof (header));
  for (int y = 0; y < r.height; ++y)
    std::memcpy (bytes.data () + sizeof (header) + row * y,
                 &coverage (r.x, r.y + y), row);
  return pinned_asset (bytes);
}

image_buffer
decode_raster (const pinned_asset &asset, std::optional<pixel_rect> window)
{
  const auto bytes = asset.bytes ();
  raster_header header;
  if (bytes.size () < sizeof (header))
    throw std::invalid_argument ("truncated mask asset");
  std::memcpy (&header, bytes.data (), sizeof (header));
  const auto full = header.bounds;
  full.validate ();
  const auto row = std::size_t (full.width) * sizeof (float);
  if (header.tag != coverage_tag
      || bytes.size () - sizeof (header) != row * full.height)
    throw std::invalid_argument ("invalid mask asset");

  const auto r = window.value_or (full);
  r.validate ();
  if (r.x < full.x || r.y < full.y || r.x + r.width > full.x + full.width
      || r.y + r.height > full.y + full.height)
    throw std::invalid_argument ("mask does not cover requested window");
  auto plane = image_buffer::allocate (r, coverage_format, header.grid);
  const auto *src = bytes.data () + sizeof (header) + row * (r.y - full.y)
                    + sizeof (float) * (r.x - full.x);
  for (int y = 0; y < r.height; ++y)
    std::memcpy (&plane (r.x, r.y + y), src + row * y,
                 sizeof (float) * r.width);
  _validate_coverage (plane);
  return plane;
}
}
