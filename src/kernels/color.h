/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <Halide.h>
#include <array>

namespace dt
{
using RGB = std::array<Halide::Expr, 3>;

template <typename Matrix>
RGB
transform (const Matrix &m, const RGB &v)
{
  // dt_apply_transposed_color_matrix stores the contributions of each input
  // together
  RGB result;
  for (int i = 0; i < 3; i++)
    result[i] = m[i] * v[0] + m[3 + i] * v[1] + m[6 + i] * v[2];
  return result;
}

// D50 and the CIELAB transition from common/colorspaces_inline_conversions.h
constexpr float d50[] = { .9642f, 1.f, .8249f };
constexpr float kappa = 24389.f / 27.f;

inline RGB
xyz_to_lab (const RGB &xyz)
{
  using namespace Halide;
  RGB f;
  for (int i = 0; i < 3; i++)
    {
      const Expr t = xyz[i] * (1.f / d50[i]);
      f[i] = select (t > 216.f / 24389.f, pow (t, 1.f / 3.f),
                     (kappa * t + 16.f) / 116.f);
    }
  return { 116.f * f[1] - 16.f, 500.f * (f[0] - f[1]),
           -200.f * (f[2] - f[1]) };
}

inline RGB
lab_to_xyz (const RGB &lab)
{
  using namespace Halide;
  const Expr y = (lab[0] + 16.f) / 116.f;
  RGB xyz = { y + lab[1] / 500.f, y, y - lab[2] / 200.f };
  for (int i = 0; i < 3; i++)
    {
      const Expr t = xyz[i];
      xyz[i]
          = d50[i]
            * select (t > 6.f / 29.f, t * t * t, (116.f * t - 16.f) / kappa);
    }
  return xyz;
}

inline Halide::Expr
encode_srgb (Halide::Expr value)
{
  using namespace Halide;
  return select (value <= .0031308f, 12.92f * value,
                 1.055f * pow (value, 1.f / 2.4f) - .055f);
}

inline Halide::Expr
decode_srgb (Halide::Expr value)
{
  using namespace Halide;
  return select (value <= .04045f, value / 12.92f,
                 pow ((value + .055f) / 1.055f, 2.4f));
}

// hue in turns, with the sector interpolation used by common/colorspaces.h
inline RGB
hue_to_rgb (Halide::Expr h, Halide::Expr low, Halide::Expr high)
{
  using namespace Halide;
  const Expr sector = h * 6.f;
  const auto channel = [&] (Expr t)
    { return low + (high - low) * min (t, 1.f, max (4.f - t, 0.f)); };
  return { channel (select (sector < 4.f, sector + 2.f, sector - 4.f)),
           channel (sector),
           channel (select (sector > 2.f, sector - 2.f, sector + 4.f)) };
}

inline RGB
hsl_to_rgb (Halide::Expr h, Halide::Expr s, Halide::Expr l)
{
  const Halide::Expr high
      = Halide::select (l < .5f, l * (1.f + s), l + s - l * s);
  return hue_to_rgb (h, 2.f * l - high, high);
}

inline Halide::Expr
hue (const RGB &v, Halide::Expr high, Halide::Expr delta)
{
  using namespace Halide;
  const Expr sector
      = select (high == v[0], (v[1] - v[2]) / delta, high == v[1],
                2.f + (v[2] - v[0]) / delta, 4.f + (v[0] - v[1]) / delta);
  const Expr h = sector / 6.f;
  return select (delta == 0.f, 0.f, h < 0.f, h + 1.f, h);
}

inline RGB
rgb_to_hsl (const RGB &v)
{
  using namespace Halide;
  const Expr high = max (v[0], v[1], v[2]), low = min (v[0], v[1], v[2]);
  const Expr delta = high - low, l = (high + low) * .5f;
  const Expr span = select (l < .5f, high + low, 2.f - high - low);
  return { hue (v, high, delta), delta / max (span, 0x1p-16f), l };
}

inline RGB
rgb_to_hsv (const RGB &v)
{
  using namespace Halide;
  const Expr high = max (v[0], max (v[1], v[2]));
  const Expr delta = high - min (v[0], min (v[1], v[2]));
  const Expr chromatic = abs (high) > 1e-6f && delta > 1e-6f;
  const Expr h = hue (v, high, delta);
  return { select (chromatic && h < 1.f, h, 0.f),
           select (chromatic, delta / high, 0.f), high };
}

inline RGB
hsv_to_rgb (const RGB &v)
{
  return hue_to_rgb (v[0], v[2] - v[1] * v[2], v[2]);
}
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
