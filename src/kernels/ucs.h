/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "color.h"

#include <cfloat>

namespace dt
{
// darktable UCS 2022 uses D65 XYZ and the lightness of the reference white
constexpr float ucs_range = 2.098883786377f;
constexpr float ucs_half = 1.12426773749357f;
constexpr float ucs_u = 1.39656225667f, ucs_v = 1.4513954287f;
constexpr float ucs_half_u = 1.49217352929f, ucs_half_v = 1.52488637914f;

inline Halide::Expr
ucs_chroma (Halide::Expr lightness, Halide::Expr m2, Halide::Expr white)
{
  using namespace Halide;
  return 15.932993652962535f * pow (lightness, .6523997524738018f)
         * pow (m2, .6007557017508491f) / white;
}

inline Halide::Expr
ucs_divisor (Halide::Expr d)
{
  using namespace Halide;
  return select (d >= 0.f, max (d, FLT_MIN), min (d, -FLT_MIN));
}

inline RGB
xyz_to_ucs_luv (const RGB &xyz)
{
  using namespace Halide;
  const Expr X = max (xyz[0], 0.f), Y = max (xyz[1], 0.f),
             Z = max (xyz[2], 0.f);
  const Expr sum = X + Y + Z;
  const Expr x = select (sum > 0.f, X / sum, .31271f);
  const Expr y = select (sum > 0.f, Y / sum, .32902f);
  const Expr d = ucs_divisor (.318707282433486f * x + 2.16743692732158f * y
                              + .291320554395942f);
  const Expr u
      = (-.783941002840055f * x + .277512987809202f * y + .153836578598858f)
        / d;
  const Expr v
      = (.745273540913283f * x - .205375866083878f * y - .165478376301988f)
        / d;
  const Expr U = ucs_u * u / (abs (u) + ucs_half_u);
  const Expr V = ucs_v * v / (abs (v) + ucs_half_v);
  const Expr a = -1.124983854323892f * U - .980483721769325f * V;
  const Expr b = 1.86323315098672f * U + 1.971853092390862f * V;
  const Expr y_hat = pow (Y, .631651345306265f);
  const Expr L = ucs_range * y_hat / (y_hat + ucs_half);
  return { L, a, b };
}

inline RGB
ucs_luv_to_jch (const RGB &luv, Halide::Expr white)
{
  const auto &[L, a, b] = luv;
  return { L / white, ucs_chroma (L, a * a + b * b, white),
           Halide::atan2 (b, a) };
}

inline RGB
xyz_to_ucs (const RGB &xyz, Halide::Expr white)
{
  return ucs_luv_to_jch (xyz_to_ucs_luv (xyz), white);
}

constexpr float ucs_max_lightness = 2.09885f;

inline Halide::Expr
ucs_luminance (Halide::Expr L)
{
  return Halide::pow (ucs_half * L / (ucs_range - L), 1.5831518565279648f);
}

inline RGB
ucs_to_xyz (const RGB &jch, Halide::Expr white)
{
  using namespace Halide;
  const Expr L = clamp (jch[0] * white, 0.f, ucs_max_lightness);
  const Expr m
      = select (L > 0.f,
                pow (jch[1] * white
                         / (15.932993652962535f * pow (L, .6523997524738018f)),
                     .8322850678616855f),
                0.f);
  const Expr a = m * cos (jch[2]), b = m * sin (jch[2]);
  const Expr U = -5.037522385190711f * a - 2.504856328185843f * b;
  const Expr V = 4.760029407436461f * a + 2.874012963239247f * b;
  const Expr u = ucs_half_u * U / (ucs_u - abs (U));
  const Expr v = ucs_half_v * V / (ucs_v - abs (V));
  const Expr d = ucs_divisor (.940254742367256f * u + v - .0256325967652889f);
  const Expr x
      = (.167171472114775f * u + .141299802443708f * v - .00801531300850582f)
        / d;
  const Expr y
      = (-.150959086409163f * u - .155185060382272f * v - .00843312433578007f)
        / d;
  const Expr Y = select (y == 0.f, 0.f, ucs_luminance (L));
  const Expr scale = select (y == 0.f, 0.f, Y / y);
  return { x * scale, Y, (1.f - x - y) * scale };
}

inline Halide::Expr
ucs_brightness (Halide::Expr j, Halide::Expr chroma)
{
  return j * (Halide::pow (chroma, 1.33654221029386f) + 1.f);
}

inline Halide::Expr
ucs_lightness (Halide::Expr brightness, Halide::Expr chroma)
{
  return brightness / (Halide::pow (chroma, 1.33654221029386f) + 1.f);
}

inline Halide::Expr
ucs_saturation (Halide::Expr chroma, Halide::Expr brightness)
{
  return Halide::select (brightness > 0.f, chroma / brightness, 0.f);
}
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
