/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/frame_output.h"
#include "tests/unit/support/cases.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/render.h"

#include <stdexcept>

using namespace dt;
using namespace dt::cases;

static rgba
_patch (const image_buffer &image, int index)
{
  const auto r = image.bounds ();
  rgba sample;
  for (int c = 0; c < 4; ++c)
    sample[c] = image (r.x + index % r.width, r.y + index / r.width, c);
  return sample;
}

int
main ()
{
  constexpr pixel_rect area{ 7, 13, 5, 3 };
  const sample_grid grid{ .5, .25, -.5 };
  const auto srgb = bind_target (
      { DT_COLORSPACE_SRGB, "", DT_INTENT_RELATIVE_COLORIMETRIC, 1, 203 });
  const auto narrow = bind_target (
      { DT_COLORSPACE_LIN_REC709, "", DT_INTENT_PERCEPTUAL, 0, 406 });
  const auto wide = bind_target (
      { DT_COLORSPACE_LIN_REC2020, "", DT_INTENT_PERCEPTUAL, 0, 406 });
  const pinned_source original (std::array<std::uint8_t, 1>{ 8 });
  revision_resources resources;
  resources.originals.emplace (original.id (), original);
  edit image{};
  image.source = original.id ();
  image.working = DT_COLORSPACE_LIN_REC2020;
  image.output = wide.settings;
  const auto root = cases::valid (image);
  auto pixels = image_buffer::allocate (
      { 5, 11, 8, 7 }, { color_model::rgb, channel_role::alpha }, grid);
  for (int i = 0; i < 15; ++i)
    for (int c = 0; c < 4; ++c)
      pixels (area.x + i % 5, area.y + i / 5, c) = chart[i][c];
  render_options options{ area, grid, render_purpose::export_file };
  const auto output = capture_request (root, resources, options);
  const auto scene
      = evaluate_photo (output, rgb_original (original.id (), pixels,
                                              DT_COLORSPACE_LIN_REC2020));
  const auto file = make_frame (*output, scene);
  if (file.display || file.target () != wide
      || file.encoding != DT_COLORSPACE_LIN_REC2020
      || file.pixels.bounds () != area || file.pixels.grid () != grid)
    return 1;
  if (_patch (file.pixels, 4) != chart[4]
      || _patch (file.pixels, 13) != chart[13]
      || _patch (encode_frame (file), 0) != chart[0])
    return 2;

  options.purpose = render_purpose::preview;
  options.display = display_targets{ wide, srgb };
  const auto proof = capture_request (root, resources, options);
  const auto first = make_frame (*proof, scene);
  // Rec.2020 red clips to pure red on the sRGB device. the expected
  // colorants are from an independent LittleCMS transform back to Rec.2020.
  constexpr rgba red709{ .62740195f, .06909549f, .01639371f, .25f };
  if (!matches (_patch (first.pixels, 5), red709)
      || !matches (_patch (first.pixels, 13),
                   { .96906067f, .99188387f, .36016859f, .75f }))
    return 3;

  options.display = display_targets{ narrow, {} };
  const auto other = capture_request (root, resources, options);
  const auto second = make_frame (*other, scene);
  constexpr rgba red2020{ 1.66049624f, -.12454709f, -.01815368f, .25f };
  if (!matches (_patch (second.pixels, 5), red2020)
      || second.encoding != DT_COLORSPACE_LIN_REC709)
    return 4;

  options.display->monitor = srgb;
  const auto moved
      = make_frame (*capture_request (root, resources, options), scene);
  const auto screen = encode_frame (moved);
  if (!matches (_patch (screen, 5), chart[5])
      || !matches (_patch (screen, 3),
                   { .73535698f, .73535698f, .73535698f, .875f }))
    return 5;
  if (first.target () != wide || first.display->proof != srgb
      || second.target () != narrow || moved.target () != srgb
      || moved.delivery != wide || file.delivery != wide)
    return 6;

  options.display = display_targets{ wide, narrow };
  const auto bright
      = make_frame (*capture_request (root, resources, options), scene);
  if (!matches (_patch (bright.pixels, 4), chart[4])
      || !matches (_patch (bright.pixels, 5),
                   { 1.0417985725f, 0.1147328049f, 0.0272216936f, .25f }))
    return 7;

  options.display.reset ();
  const auto web
      = make_frame (*capture_request (root, resources, options, srgb), scene);
  if (web.delivery != srgb || web.encoding != DT_COLORSPACE_LIN_REC709
      || !matches (_patch (web.pixels, 5), chart[5])
      || !matches (_patch (encode_frame (web), 3), _patch (screen, 3)))
    return 8;
  try
    {
      options.purpose = render_purpose::preview;
      options.display = display_targets{ narrow, srgb, true };
      make_frame (*capture_request (root, resources, options), scene);
      return 9;
    }
  catch (const std::invalid_argument &)
    {
    }

  pixels (7, 14, 0) = 0;
  if (_patch (file.pixels, 5) != chart[5]
      || !matches (_patch (first.pixels, 5), red709))
    return 10;
}
