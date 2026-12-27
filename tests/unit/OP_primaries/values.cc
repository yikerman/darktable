/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/primaries/settings.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/operations.h"

#include <cmath>
#include <iostream>
#include <numbers>

using namespace dt;
using namespace dt::ops;

namespace
{
constexpr auto degree = std::numbers::pi_v<float> / 180;

struct reference
{
  dt_colorspaces_color_profile_type_t working;
  primaries_settings settings;
  std::array<double, 9> matrix;
};

// solved by locating the ray on the original triangle in barycentric
// coordinates and imposing its new white in XYZ (primaries.c:97-119)
constexpr primaries_settings quarter{ .red_hue = 90 * degree };
constexpr primaries_settings tint{ .achromatic_tint_hue = -68 * degree,
                                   .achromatic_tint_purity = .16f };
constexpr primaries_settings mixed{ .red_hue = 17 * degree,
                                    .red_purity = .27f,
                                    .green_hue = -23 * degree,
                                    .green_purity = -.35f,
                                    .blue_hue = 47 * degree,
                                    .blue_purity = .40f,
                                    .achromatic_tint_hue = -68 * degree,
                                    .achromatic_tint_purity = .16f };
constexpr std::array references{
  reference{ DT_COLORSPACE_LIN_REC709, {}, { 1, 0, 0, 0, 1, 0, 0, 0, 1 } },
  reference{
      DT_COLORSPACE_LIN_REC2020,
      {},
      { 1, .000024775, .002424501, 0, .999975225, 0, 0, 0, .997575499 } },
  reference{ DT_COLORSPACE_LIN_REC709,
             quarter,
             { 1, 3.688329526, 0, 0, -2.688329526, 0, 0, 0, 1 } },
  reference{
      DT_COLORSPACE_LIN_REC2020,
      quarter,
      { 1, 1.766708403, .002424501, 0, -.766708403, 0, 0, 0, .997575499 } },
  reference{ DT_COLORSPACE_LIN_REC709,
             tint,
             { 1.254013111, 0, 0, 0, .906278597, 0, 0, 0, 1.176168575 } },
  reference{ DT_COLORSPACE_LIN_REC709,
             mixed,
             { -.606930357, -.090083604, .045889609, .785796608, 1.180782129,
               .275735175, 1.075146860, -.184419928, .854543791 } },
  reference{ DT_COLORSPACE_LIN_REC2020,
             mixed,
             { -.240542927, -.047928188, .023348178, .646431893, 1.178039494,
               .235458200, .747099100, -.207092770, .945072671 } },
  reference{ DT_COLORSPACE_PROPHOTO_RGB,
             mixed,
             { -.104333519, -.023484872, .011904585, .603214356, 1.158657294,
               .230076622, .661295783, -.200010082, .988071017 } },
  reference{
      DT_COLORSPACE_LIN_REC709, { .red_hue = std::numbers::pi_v<float> }, {} }
};
}

int
main ()
{
  constexpr std::array<std::array<float, 4>, 7> samples{
    { { 0, 0, 0, 0 },
      { 1, 0, 0, .125 },
      { 0, 1, 0, .25 },
      { 0, 0, 1, .5 },
      { .5, .5, .5, .75 },
      { 2, -.5, .3f, .875 },
      { -3, 2, 12, 1 } }
  };
  const pixel_rect window{ 5, -2, int (samples.size ()), 1 };
  auto input = image_buffer::allocate (
      window, { color_model::rgb, channel_role::alpha }, { .5 });
  for (std::size_t i = 0; i != samples.size (); ++i)
    for (int c = 0; c != 4; ++c)
      input (window.x + int (i), window.y, c) = samples[i][c];

  for (const auto &[working, settings, matrix] : references)
    {
      const auto op = present (bind_operation (settings));
      const auto context
          = cases::context_of (input, pixel_rect{ 0, -4, 20, 6 }, working);
      const auto result = run_operation (input, op, context, backend::cpu,
                                         memory_budget (SIZE_MAX))
                              .pixels;
      if (result.bounds () != window || result.grid () != input.grid ()
          || result.format () != input.format ())
        return 1;
      for (std::size_t i = 0; i != samples.size (); ++i)
        {
          const auto &[r, g, b, alpha] = samples[i];
          const auto x = window.x + int (i);
          for (int c = 0; c != 3; ++c)
            {
              const auto expected
                  = matrix[c] * r + matrix[3 + c] * g + matrix[6 + c] * b;
              const auto actual = result (x, window.y, c);
              if (!(std::abs (actual - expected)
                    <= 3e-6 * std::max (1., std::abs (expected))))
                {
                  std::cerr << "working " << working << ", swatch " << i
                            << ", channel " << c << ": " << actual
                            << " expected " << expected << '\n';
                  return 2;
                }
            }
          if (result (x, window.y, 3) != alpha)
            return 3;
        }
    }

  edit image;
  image.working = DT_COLORSPACE_LIN_REC709;
  image.stack.push_back ({ { 7 }, mixed });
  const auto root = cases::valid (image);
  const auto recovered = decode_edit (encode_edit (root));
  if (*recovered != *root
      || recovered->stack.front ().params.as<primaries_settings> () != mixed)
    return 4;

  auto invalid = operation_values (mixed);
  invalid.fields.at ("achromatic_tint_purity") = 1.f;
  if (bind_operation (invalid))
    return 5;
}
