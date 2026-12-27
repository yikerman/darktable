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
// JzAzBz constants and transposed D65 matrices from
// common/colorspaces_inline_conversions.h
constexpr float jz_b = 1.15f, jz_g = .66f;
constexpr float jz_c1 = .8359375f, jz_c2 = 18.8515625f, jz_c3 = 18.6875f;
constexpr float jz_n = .159301758f, jz_p = 134.034375f;
constexpr float jz_d = -.56f, jz_d0 = 1.6295499532821566e-11f;
constexpr float izab_to_lms[] = { 1.f,
                                  1.f,
                                  1.f,
                                  .1386050432715393f,
                                  -.1386050432715393f,
                                  -.0960192420263190f,
                                  .0580473161561189f,
                                  -.0580473161561189f,
                                  -.8118918960560390f };

inline RGB
xyz_to_jzazbz (const RGB &xyz)
{
  using namespace Halide;
  constexpr float matrix[]
      = { .41478972f, -.2015100f, -.0166008f, .57999900f, 1.1206490f,
          .2648000f,  .01464800f, .0531008f,  .6684799f };
  const RGB adjusted = { jz_b * xyz[0] - (jz_b - 1.f) * xyz[2],
                         jz_g * xyz[1] - (jz_g - 1.f) * xyz[0], xyz[2] };
  const RGB lms = transform (matrix, adjusted);
  RGB t, pq;
  for (int i = 0; i < 3; i++)
    {
      t[i] = pow (max (lms[i] * 1e-4f, 0.f), jz_n);
      // evaluating log(P/Q) as 2 atanh((P-Q)/(P+Q)) avoids rounding P/Q
      // near one before raising it to jz_p. The argument stays within +/-0.09
      const Expr v = ((jz_c1 - 1.f) + (jz_c2 - jz_c3) * t[i])
                     / ((jz_c1 + 1.f) + (jz_c2 + jz_c3) * t[i]);
      const Expr w = v * v;
      pq[i] = exp ((2.f * jz_p) * v
                   * (1.f + w * (1.f / 3.f + w * (1.f / 5.f + w / 7.f))));
    }

  // preserve hue near neutral by propagating the relative cone difference
  // r = (x-y)/(x+y) through each power as tanh(a atanh(r))
  const auto power_difference = [] (Expr r, float a)
    {
      const float b = a * a;
      const Expr r2 = r * r;
      return a * r
             * (1.f
                + ((1.f - b) / 3.f) * r2
                      * (1.f + ((3.f - 2.f * b) / 5.f) * r2));
    };
  const auto diff = [&] (int i)
    {
      const Expr delta = (matrix[i] - matrix[1]) * adjusted[0]
                         + (matrix[3 + i] - matrix[4]) * adjusted[1]
                         + (matrix[6 + i] - matrix[7]) * adjusted[2];
      const Expr cones = lms[i] + lms[1];
      // use the series only where both |r| and |a r| are below 1/16
      const Expr close = abs (delta) < cones / 16.f;
      const Expr rel
          = power_difference (select (close, delta / cones, 0.f), jz_n);
      const Expr sum = t[i] + t[1];
      const Expr d = (jz_c2 - jz_c1 * jz_c3) * sum * rel
                     / (2.f * jz_c1 + (jz_c2 + jz_c1 * jz_c3) * sum
                        + (2.f * jz_c2 * jz_c3) * t[i] * t[1]);
      return select (close && abs (jz_p * d) < 1.f / 16.f,
                     power_difference (d, jz_p) * (pq[i] + pq[1]),
                     pq[i] - pq[1]);
    };
  const Expr dl = diff (0), ds = diff (2);
  const Expr iz = .5f * (pq[0] + pq[1]);
  return { max ((1.f + jz_d) * iz / (1.f + jz_d * iz) - jz_d0, 0.f),
           3.524f * dl + .542708f * ds, .199076f * dl - 1.295875f * ds };
}

inline RGB
xyz_to_jzczhz (const RGB &xyz)
{
  using namespace Halide;
  const RGB jab = xyz_to_jzazbz (xyz);
  const Expr a = jab[1], b = jab[2], h = atan2 (b, a) / 6.283185307179586f;
  return { jab[0], sqrt (a * a + b * b),
           select (a == 0.f && b == 0.f, 0.f, h < 0.f, 1.f + h, h) };
}

inline RGB
xyz_d50_to_d65 (const RGB &xyz)
{
  // Bradford adaptation from dt_XYZ_D50_2_XYZ_D65
  constexpr float to_d65[]
      = { .9555766f,  -.0282895f, .0122982f, -.0230393f, 1.0099416f,
          -.0204830f, .0631636f,  .0210077f, 1.3299098f };
  return transform (to_d65, xyz);
}

inline Halide::Expr
jz_to_iz (Halide::Expr jz)
{
  const Halide::Expr j = jz + jz_d0;
  return Halide::max (j / (1.f + jz_d - jz_d * j), 0.f);
}

inline Halide::Expr
clip_jz_chroma (Halide::Expr jz, Halide::Expr chroma, Halide::Expr cos_h,
                Halide::Expr sin_h)
{
  using namespace Halide;
  const Expr iz = jz_to_iz (jz);
  // each cone gives a linear bound on chroma at fixed hue and lightness
  for (int i = 0; i < 3; i++)
    {
      const Expr slope
          = izab_to_lms[3 + i] * cos_h + izab_to_lms[6 + i] * sin_h;
      chroma = select (iz + chroma * slope < 0.f, -iz / slope, chroma);
    }
  return max (chroma, 0.f);
}

inline RGB
jzazbz_to_xyz (const RGB &jab)
{
  using namespace Halide;
  constexpr float matrix[]
      = { 1.9242264357876067f,  .3503167620949991f,  -.0909828109828475f,
          -1.0047923125953657f, .7264811939316552f,  -.3127282905230739f,
          .0376514040306180f,   -.0653844229480850f, 1.5227665613052603f };
  RGB lms = transform (izab_to_lms, { jz_to_iz (jab[0]), jab[1], jab[2] });
  for (auto &cone : lms)
    {
      // t = cone^(1/p) is close to one. compute (t-1)/(t+1) directly
      // with the [3/4] Pade approximation of tanh on |v| < .34
      const Expr v = log (max (cone, FLT_MIN)) * (.5f / jz_p);
      const Expr w = v * v;
      const Expr q = v * (105.f + 10.f * w) / (105.f + w * (45.f + w));
      const Expr top = (1.f - jz_c1) + (1.f + jz_c1) * q;
      const Expr bottom = (jz_c2 - jz_c3) - (jz_c2 + jz_c3) * q;
      cone = 10000.f * pow (max (top / bottom, 0.f), 1.f / jz_n);
    }
  const RGB xyz = transform (matrix, lms);
  const Expr x = (xyz[0] + (jz_b - 1.f) * xyz[2]) / jz_b;
  return { x, (xyz[1] + (jz_g - 1.f) * x) / jz_g, xyz[2] };
}
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
