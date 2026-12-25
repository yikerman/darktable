/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/input.h"
#include "ops/channelmixerrgb/settings.h"
#include "ops/demosaic/settings.h"
#include "ops/rawprepare/settings.h"
#include "ops/temperature/settings.h"
#include "runtime/camera.h"
#include "runtime/photo.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/profile.h"
#include "tests/unit/support/render.h"

#include <cmath>

using namespace dt;

static bool
_near (float x, float y)
{
  return std::abs (x - y) < 5e-6f;
}

static bool
_matches (const image_buffer &image, int x, int y,
          std::array<float, 3> expected)
{
  for (int c = 0; c < 3; ++c)
    if (!_near (image (x, y, c), expected[c]))
      return false;
  return image (x, y, 3) == 1.f;
}

static bool
_rejects (auto operation)
{
  try
    {
      operation ();
    }
  catch (const std::invalid_argument &)
    {
      return true;
    }
  return false;
}

static evaluated_image
_render (const pinned_source &source, const decoded_image &input,
         const edit &image, render_options options)
{
  revision_resources resources;
  resources.originals.emplace (source.id (), source);
  return evaluate_photo (capture_request (std::make_shared<const edit> (image),
                                          resources, std::move (options)),
                         input);
}

int
main ()
{
  cases::profile paths;
  const auto path = paths.output / "chart.dng";
  cases::write_bayer (path, false, { 64, 65, 66, 67 });
  const auto source = pinned_source::read (path).value ();
  auto sensor = decode_source (source);
  edit image{};
  image.source = source.id ();
  image.input = input_kind::bayer;
  image.stack = { { instance_id{ 3 }, rawprepare_settings{} },
                  { instance_id{ 6 }, temperature_settings{} },
                  { instance_id{ 4 }, demosaic_settings{} },
                  { instance_id{ 5 }, channelmixerrgb_settings{} } };
  const auto raw = cases::normalized (sensor);
  if (raw.bounds () != pixel_rect{ 1, 1, 5, 3 }
      || raw.format ().role != channel_role::sensor
      || !_near (raw (1, 1), 236.f / 959) || !_near (raw (2, 1), 136.f / 958)
      || !_near (raw (1, 2), 37.f / 957) || !_near (raw (2, 2), 1.f / 956)
      || raw (4, 2) != 1)
    return 1;

  constexpr pixel_rect region{ 0, 0, 3, 5 };
  render_options developed{ region };
  developed.through = instance_id{ 4 };
  developed.detail = true;
  const auto first = _render (source, sensor, image, developed);
  if (first.pixels.bounds () != region || !first.detail
      || first.detail->bounds () != region
      || first.detail->format ().role != channel_role::coverage
      || !(first.detail.value () (1, 2) > 0))
    return 2;

  // the top-left blue site moves to (2,0). R comes from (2,2), G is the
  // average of both neighbors. Bradford D65 to D50, then linear Rec.709
  if (!_matches (first.pixels, 2, 0, { -.26923683f, .17959143f, .26491175f }))
    return 3;
  const auto before = _render (source, sensor, image, { region }).pixels;
  if (!_matches (before, 2, 0, { -.17603045f, .13768207f, .35158289f }))
    return 4;

  const temperature_settings custom{ 1.5f, 1.f, 1.25f, 1.f };
  auto edited = image;
  edited.stack[1].params = custom;
  const auto again = _render (source, sensor, edited, { region }).pixels;
  if (!_matches (again, 2, 0, { -.25511507f, .16222366f, .35682748f }))
    return 5;
  const auto illuminant
      = camera_illuminant (read_camera (sensor.facts), { 1.5f, 1, 1.25f, 1 });
  if (!_near (illuminant[0], .72287339f) || illuminant[1] != 1.f
      || !_near (illuminant[2], .78051334f))
    return 7;
  const float sum = illuminant[0] + illuminant[1] + illuminant[2];
  edited.stack.back ().params
      = channelmixerrgb_settings{ scene_illuminant::custom,
                                  illuminant[0] / sum, 1 / sum };
  if (!_matches (_render (source, sensor, edited, { region }).pixels, 2, 0,
                 { -.25511507f, .16222366f, .35682748f }))
    return 8;

  auto wide = image;
  wide.working = DT_COLORSPACE_LIN_REC2020;
  wide.stack[1].enabled = false;
  auto alternate = sensor;
  alternate.facts.xyz_to_camera
      = std::array{ .80f, -.10f, .05f, -.03f, .9f, .15f, .025f, -.14f, .7f };
  for (int orientation = 1; orientation <= 8; ++orientation)
    {
      alternate.facts.exif_orientation = orientation;
      const grid_map map (alternate.facts.active, orientation);
      render_options options{ map.bounds () };
      options.through = instance_id{ 4 };
      const auto turned = _render (source, alternate, wide, options);
      if (photo_bounds (wide, alternate) != map.bounds ())
        return 6;
      const auto point = map.forward ({ 1, 1 });
      if (turned.detail
          || !_matches (turned.pixels, int (point.x), int (point.y),
                        { -.09394832f, .11071642f, .22335271f }))
        return 9;
    }

  // fractions .25, .5, .375 scaled by reciprocal gains form uniform
  // 2.0, even at the outermost sensor sites
  constexpr std::uint16_t base[]{ 32, 64, 96, 128 };
  constexpr float samples[]{ .25f, .5f, .375f };
  sensor.facts.white = 2048;
  sensor.facts.black = { 32, 64, 96, 128 };
  sensor.facts.full = { 0, 0, 16, 12 };
  sensor.facts.active = { 3, 1, 11, 9 };
  auto mosaic = sample_buffer<std::uint16_t>::allocate (
      sensor.facts.full, { color_model::none, channel_role::sensor });
  sensor.pixels = mosaic;
  image.stack[1].params = temperature_settings{ 8, 4, 16.f / 3, 1 };
  for (const auto cfa :
       { bayer_pattern{ { 0, 1, 1, 2 } }, bayer_pattern{ { 1, 0, 2, 1 } },
         bayer_pattern{ { 1, 2, 0, 1 } }, bayer_pattern{ { 2, 1, 1, 0 } } })
    {
      sensor.facts.cfa = cfa;
      for (int y = 0; y < 12; ++y)
        for (int x = 0; x < 16; ++x)
          {
            const int black = base[2 * (y % 2) + x % 2];
            mosaic (x, y) = black + (2048 - black) * samples[cfa.at (x, y)];
          }
      developed.region = { 0, 0, 9, 11 };
      const auto flat = _render (source, sensor, image, developed);
      for (int y = 0; y < 11; ++y)
        for (int x = 0; x < 9; ++x)
          if (!_matches (flat.pixels, x, y, { 2, 2, 2 })
              || !_near ((*flat.detail) (x, y), 0.f))
            return 10;
    }
  mosaic (3, 1) = 0;
  if (!_near (cases::normalized (sensor) (3, 1), -128.f / (2048 - 128)))
    return 11;
  if (!_rejects ([&] { camera_illuminant ({}, { 1.5f, 1, 1.25f, 1 }); })
      || valid_operation (temperature_settings{ 1, 0 }))
    return 12;
  sensor.facts.xyz_to_camera
      = std::array<float, 9>{ 1, 0, 0, 1, 0, 0, 0, 0, 1 };
  if (!_rejects ([&] { _render (source, sensor, image, developed); }))
    return 14;
}
