/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/point.h"
#include "tests/unit/support/cases.h"

#include <stdexcept>

using namespace dt;
using namespace dt::cases;

static rgba
_patch (const image_buffer &image, int i)
{
  const int x = chart_region.x + i % chart_region.width;
  const int y = chart_region.y + i / chart_region.width;
  return { image (x, y, 0), image (x, y, 1), image (x, y, 2),
           image (x, y, 3) };
}

static bool
_near (const rgba &actual, const rgba &expected, float tolerance)
{
  for (int c = 0; c < 3; ++c)
    if (!(std::abs (actual[c] - expected[c]) <= tolerance))
      return false;
  return actual[3] == expected[3];
}

int
main ()
{
  constexpr auto r = chart_region;
  constexpr pixel_rect region{ r.x, r.y, r.width, r.height };
  constexpr sample_grid grid{ .5, .25, -.5 };
  auto image = image_buffer::allocate (
      region, { color_model::rgb, channel_role::alpha }, grid);
  for (int i = 0; i < r.width * r.height; ++i)
    for (int c = 0; c < 4; ++c)
      image (r.x + i % r.width, r.y + i / r.width, c) = chart[i][c];

  const auto exposed = apply_exposure (image, { .125f, 2.f });
  if (!matches (_patch (exposed, 0), { .375f, -.75f, 3.75f, .75f })
      || !matches (_patch (exposed, 14), { .25f, 0, -.25f, .5f })
      || _patch (image, 0) != chart[0])
    return 1;
  if (exposed.bounds () != region || exposed.grid () != grid
      || exposed.format () != image.format ())
    return 2;
  try
    {
      apply_color_contrast (image, {});
      return 3;
    }
  catch (const std::invalid_argument &)
    {
    }
  try
    {
      rgb_to_lab (image, DT_COLORSPACE_SRGB);
      return 4;
    }
  catch (const std::invalid_argument &)
    {
    }

  constexpr color_contrast contrast{ .5f, 2, 1.25f, -3 };
  for (auto profile : { DT_COLORSPACE_LIN_REC709, DT_COLORSPACE_LIN_REC2020 })
    {
      const auto lab = rgb_to_lab (image, profile);
      if (lab.format ().model != color_model::lab || lab.grid () != grid
          || lab.bounds () != region)
        return 5;
      if (!_near (_patch (lab, 4), { 100, 0, 0, 1 }, .0001f))
        return 6;

      // independent LittleCMS linear RGB to Lab transforms for the three
      // primaries
      constexpr rgba rec709[] = { { 54.28934f, 80.81431f, 69.88659f, .25f },
                                  { 87.81978f, -79.27312f, 80.98968f, .5f },
                                  { 29.56471f, 68.28760f, -112.03388f, 1 } };
      constexpr rgba rec2020[] = { { 59.80196f, 116.89794f, 106.75577f, .25f },
                                   { 85.77327f, -160.70632f, 109.22199f, .5f },
                                   { 25.44620f, 74.44273f, -126.24801f, 1 } };
      const bool narrow = profile == DT_COLORSPACE_LIN_REC709;
      for (int i = 0; i < 3; ++i)
        if (!_near (_patch (lab, 5 + i), narrow ? rec709[i] : rec2020[i],
                    .0002f))
          return 7;

      const auto roundtrip = lab_to_rgb (lab, profile);
      for (int i = 0; i < r.width * r.height; ++i)
        if (!_near (_patch (roundtrip, i), chart[i], .000005f))
          return 8;

      const auto adjusted = apply_color_contrast (lab, contrast);
      if (!_near (_patch (adjusted, 4), { 100, 2, -3, 1 }, .0002f))
        return 9;
      const auto rgb = lab_to_rgb (adjusted, profile);
      const rgba red = narrow
                           ? rgba{ .63382167f, .11542933f, -.02119866f, .25f }
                           : rgba{ .63107693f, .15394701f, -.02243293f, .25f };
      if (!_near (_patch (rgb, 5), red, .000005f)
          || rgb.format () != image.format ())
        return 10;

      const auto chain = lab_to_rgb (
          apply_color_contrast (rgb_to_lab (exposed, profile), {}), profile);
      for (int i = 0; i < r.width * r.height; ++i)
        if (!_near (_patch (chain, i), _patch (exposed, i), .00001f))
          return 11;
    }

  auto pad = image_buffer::allocate (
      { -4, 0, 3, 2 }, { color_model::lab, channel_role::padding }, grid);
  auto tile = pad.crop ({ -3, 1, 1, 1 });
  tile (-3, 1, 0) = 45;
  tile (-3, 1, 1) = 300;
  tile (-3, 1, 2) = -200;
  tile (-3, 1, 3) = 99;
  const auto bounded = apply_color_contrast (tile, { 1, 0, 1, 0, false });
  if (bounded.format () != tile.format ()
      || bounded.bounds () != tile.bounds () || bounded (-3, 1, 0) != 45
      || bounded (-3, 1, 1) != 128 || bounded (-3, 1, 2) != -128
      || bounded (-3, 1, 3) != 99)
    return 12;
}
