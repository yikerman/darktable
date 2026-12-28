/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/input.h"
#include "runtime/frame_output.h"
#include "tests/unit/COLOR_BOUNDARY/check.h"
#include "tests/unit/support/edits.h"

using namespace dt;
using cases::check;

static bound_target
_target (dt_colorspaces_color_profile_type_t type, float peak = 203)
{
  return bind_target ({ type, "", DT_INTENT_RELATIVE_COLORIMETRIC, 0, peak });
}

int
main ()
{
  const pinned_source source (std::array<std::uint8_t, 1>{ 7 });
  revision_resources resources;
  resources.originals.emplace (source.id (), source);
  edit image{};
  image.source = source.id ();
  image.working = DT_COLORSPACE_LIN_REC709;
  const auto srgb = _target (DT_COLORSPACE_SRGB);
  constexpr pixel_rect area{ 11, 7, 40, 25 };
  auto pixels = image_buffer::allocate (
      area, { color_model::rgb, channel_role::alpha });
  const auto frame = [&] (const bound_target &monitor, bool inspect = true)
    {
      render_options options{ area };
      options.display = display_targets{ monitor };
      const auto request = capture_request (cases::valid (image), resources,
                                            options, _target (image.working));
      return make_frame (*request, { pixels, {} }, inspect);
    };
  for (int y = area.y; y < area.y + area.height; ++y)
    for (int x = area.x; x < area.x + area.width; ++x)
      {
        pixels (x, y, 0) = pixels (x, y, 1) = pixels (x, y, 2) = .5f;
        pixels (x, y, 3) = 1;
      }

  // develop/frame.c:270-285 counts strictly more than one in a thousand
  pixels (11, 7, 2) = -.1f;
  check (!frame (srgb).exceeds_display_gamut);
  pixels (50, 31, 0) = -.00999f;
  check (!frame (srgb).exceeds_display_gamut);
  pixels (50, 31, 0) = -.01001f;
  check (frame (srgb).exceeds_display_gamut);
  pixels (50, 31, 1) = pixels (50, 31, 2) = .00999f;
  check (!frame (srgb).exceeds_display_gamut);
  pixels (50, 31, 1) = .01001f;
  check (frame (srgb).exceeds_display_gamut);
  check (!frame (_target (image.working, 406)).exceeds_display_gamut);
  check (!frame (srgb, false).exceeds_display_gamut);

  // saturated Rec.2020 red is outside both sRGB and P3 before encoding
  image.working = DT_COLORSPACE_LIN_REC2020;
  pixels (50, 31, 0) = pixels (50, 31, 1) = pixels (50, 31, 2) = .5f;
  for (int x : { 11, 12 })
    {
      pixels (x, 7, 0) = 1;
      pixels (x, 7, 1) = pixels (x, 7, 2) = 0;
    }
  const auto file = bind_target ({ DT_COLORSPACE_FILE, "matrix.icc",
                                   DT_INTENT_RELATIVE_COLORIMETRIC, 0, 203 },
                                 builtin_icc (DT_COLORSPACE_SRGB));
  for (const auto &target : { srgb, _target (DT_COLORSPACE_DISPLAY_P3), file })
    {
      const auto checked = frame (target);
      const auto plain = frame (target, false);
      check (checked.exceeds_display_gamut && !plain.exceeds_display_gamut);
      check (checked.delivery == plain.delivery && !checked.warnings);
      const auto a = encode_frame (checked), b = encode_frame (plain);
      for (int y = area.y; y < area.y + area.height; ++y)
        for (int x = area.x; x < area.x + area.width; ++x)
          for (int c = 0; c < 4; ++c)
            check (a (x, y, c) == b (x, y, c)
                   && checked.pixels (x, y, c) == plain.pixels (x, y, c));
    }
}
