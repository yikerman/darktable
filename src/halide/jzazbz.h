/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "color.h"

namespace dt
{
// JzAzBz constants and transposed D65 matrices from common/colorspaces_inline_conversions.h
constexpr float jz_b = 1.15f, jz_g = .66f;
constexpr float jz_c1 = .8359375f, jz_c2 = 18.8515625f, jz_c3 = 18.6875f;
constexpr float jz_n = .159301758f, jz_p = 134.034375f;
constexpr float jz_d = -.56f, jz_d0 = 1.6295499532821566e-11f;
constexpr float izab_to_lms[] = {
  1.f,                1.f,                 1.f,
  .1386050432715393f, -.1386050432715393f, -.0960192420263190f,
  .0580473161561189f, -.0580473161561189f, -.8118918960560390f
};

inline RGB xyz_to_jzazbz(const RGB &xyz)
{
  using namespace Halide;
  constexpr float matrix[] = { .41478972f, -.2015100f, -.0166008f,
                               .57999900f, 1.1206490f, .2648000f,
                               .01464800f, .0531008f, .6684799f };
  RGB lms = transform(matrix, { jz_b * xyz[0] - (jz_b - 1.f) * xyz[2],
                                 jz_g * xyz[1] - (jz_g - 1.f) * xyz[0], xyz[2] });
  for(auto &cone : lms)
  {
    const Expr t = pow(max(cone * 1e-4f, 0.f), jz_n);
    cone = pow((jz_c1 + jz_c2 * t) / (1.f + jz_c3 * t), jz_p);
  }
  const Expr iz = .5f * (lms[0] + lms[1]);
  return { max((1.f + jz_d) * iz / (1.f + jz_d * iz) - jz_d0, 0.f),
           3.524f * (lms[0] - lms[1]) + .542708f * (lms[2] - lms[1]),
           .199076f * (lms[0] - lms[2]) + 1.096799f * (lms[1] - lms[2]) };
}

inline RGB xyz_to_jzczhz(const RGB &xyz)
{
  using namespace Halide;
  const RGB jab = xyz_to_jzazbz(xyz);
  const Expr a = jab[1], b = jab[2], h = atan2(b, a) / 6.283185307179586f;
  return { jab[0], sqrt(a * a + b * b), select(a == 0.f && b == 0.f, 0.f, h < 0.f, 1.f + h, h) };
}

inline RGB xyz_d50_to_d65(const RGB &xyz)
{
  // Bradford adaptation from dt_XYZ_D50_2_XYZ_D65
  constexpr float to_d65[] = { .9555766f, -.0282895f, .0122982f,
                               -.0230393f, 1.0099416f, -.0204830f,
                                .0631636f, .0210077f, 1.3299098f };
  return transform(to_d65, xyz);
}

inline Halide::Expr jz_to_iz(Halide::Expr jz)
{
  const Halide::Expr j = jz + jz_d0;
  return Halide::max(j / (1.f + jz_d - jz_d * j), 0.f);
}

inline Halide::Expr clip_jz_chroma(Halide::Expr jz, Halide::Expr chroma,
                                   Halide::Expr cos_h, Halide::Expr sin_h)
{
  using namespace Halide;
  const Expr iz = jz_to_iz(jz);
  // each cone gives a linear bound on chroma at fixed hue and lightness
  for(int i = 0; i < 3; i++)
  {
    const Expr slope = izab_to_lms[3+i] * cos_h + izab_to_lms[6+i] * sin_h;
    chroma = select(iz + chroma * slope < 0.f, -iz / slope, chroma);
  }
  return max(chroma, 0.f);
}

inline RGB jzazbz_to_xyz(const RGB &jab)
{
  using namespace Halide;
  constexpr float matrix[] = { 1.9242264357876067f, .3503167620949991f, -.0909828109828475f,
                              -1.0047923125953657f, .7264811939316552f, -.3127282905230739f,
                               .0376514040306180f, -.0653844229480850f, 1.5227665613052603f };
  RGB lms = transform(izab_to_lms, { jz_to_iz(jab[0]), jab[1], jab[2] });
  for(auto &cone : lms)
  {
    const Expr t = pow(max(cone, 0.f), 1.f / jz_p);
    cone = 10000.f * pow(max((jz_c1 - t) / (jz_c3 * t - jz_c2), 0.f), 1.f / jz_n);
  }
  const RGB xyz = transform(matrix, lms);
  const Expr x = (xyz[0] + (jz_b - 1.f) * xyz[2]) / jz_b;
  return { x, (xyz[1] + (jz_g - 1.f) * x) / jz_g, xyz[2] };
}
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
