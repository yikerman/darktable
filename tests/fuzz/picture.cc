/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

// files that our own code takes apart, as far as a picture on the screen. the
// libraries behind other formats have their own fuzzing

#include "codecs/dng_profile.h"
#include "codecs/input.h"
#include "codecs/render_assets.h"
#include "runtime/camera_profile.h"
#include "runtime/photo.h"
#include "tests/fuzz/fuzz.hpp"

#include <cmath>
#include <cstring>
#include <new>

using namespace dt;

static bool
_starts (std::span<const std::uint8_t> bytes, std::string_view magic)
{
  return text (bytes).starts_with (magic);
}

static void
_bounded (const image_buffer &image)
{
  const auto r = image.bounds ();
  for (int y = r.y; y < r.y + r.height; ++y)
    for (int x = r.x; x < r.x + r.width; ++x)
      for (int c = 0; c < image.channels (); ++c)
        require (std::abs (image (x, y, c)) <= 1e9f);
}

static void
_picture (std::span<const std::uint8_t> bytes)
{
  if (!(_starts (bytes, "P") || _starts (bytes, "#?")
        || _starts (bytes, "qoif") || _starts (bytes, "II")
        || _starts (bytes, "MM")))
    return;
  const pinned_source source (bytes);
  // a false size is refused before it takes memory
  const decode_admission admit = [] (std::size_t size)
    {
      if (size > 16 << 20)
        throw std::bad_alloc ();
    };
  const auto original
      = decode_source (source, decode_quality::full, {}, admit);
  if (const auto *samples = std::get_if<image_buffer> (&original.pixels))
    _bounded (*samples);

  const auto image = initial_edit (original);
  const auto bounds = photo_bounds (*image, original);
  if (std::int64_t (bounds.width) * bounds.height > 128 * 128)
    return;
  revision_resources available;
  available.originals.emplace (source.id (), source);
  evaluate_photo (capture_request (image, available, { bounds }), original);
  if (!original.facts.dng || !original.facts.dng->profile)
    return;
  const auto shown = validate_order (with_colors (
      *image, { .input = input_color{ DT_COLORSPACE_DNG_LOOK } }));
  require (shown.has_value ());
  evaluate_photo (capture_request (*shown, available, { bounds }), original);
}

// a profile that can be read gives finite samples, or fits no camera
static void
_profile (std::span<const std::uint8_t> bytes)
{
  const pinned_asset file (bytes);
  read_dcp (bytes);
  input_facts facts{};
  facts.decoder = image_decoder::bayer;
  facts.as_shot_neutral = { .5f, 1, .7f };
  const camera_profile profile (facts, { DT_COLORSPACE_FILE, file.id () },
                                { { file.id (), file } },
                                DT_COLORSPACE_LIN_REC2020, { 2, 1, 1.5f, 1 });
  auto image = image_buffer::allocate (
      { 0, 0, 5, 5 }, { color_model::rgb, channel_role::alpha });
  constexpr float samples[]{ -1e9f, -.1f, 0, .3f, 1e9f, 1, 7 };
  for (int i = 0; i < 100; ++i)
    image (i / 4 % 5, i / 20, i % 4) = samples[(i + i / 7) % 7];
  const auto result
      = on_host ([&] (device_chain &chain)
                   { return apply_profile (chain, image, profile); });
  for (int i = 0; i < 100; ++i)
    require (std::isfinite (result (i / 4 % 5, i / 20, i % 4)));
}

void
fuzz (std::span<const std::uint8_t> bytes)
{
  // whatever stops a decoder is an exception, and memory that it has not
  try
    {
      switch (choose (bytes, 8))
        {
        case 0:
          return _bounded (decode_raster (pinned_asset (bytes)));
        case 2:
          return _profile (bytes);
        default:
          _picture (bytes);
        }
    }
  catch (const std::exception &)
    {
    }
}
