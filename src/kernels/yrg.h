/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "color.h"

namespace dt
{
constexpr float to_lms[] = { .95f, .05f, 0.f, .38f, .62f, 0.f, 0.f, .03f, .97f };
constexpr float to_grading[] = { 1.08771930f, -.0877193f, 0.f,
                                 -.66666667f, 1.66666667f, 0.f,
                                 .02061856f, -.05154639f, 1.03092784f };

inline Halide::Expr lms_luminance(const RGB &lms)
{
  return .68990272f * lms[0] + .34832189f * lms[1];
}

inline RGB lms_to_yrg(RGB lms)
{
  const Halide::Expr Y = lms_luminance(lms);
  const Halide::Expr sum = lms[0] + lms[1] + lms[2];
  for(auto &v : lms) v = Halide::select(sum == 0.f, 0.f, v / sum);
  const RGB rgb = dt::transform(to_grading, lms);
  return { Y, rgb[0], rgb[1] };
}

inline RGB yrg_to_lms(const RGB &yrg)
{
  RGB lms = dt::transform(to_lms, { yrg[1], yrg[2], 1.f - yrg[1] - yrg[2] });
  const Halide::Expr denom = lms_luminance(lms);
  const Halide::Expr scale = Halide::select(denom == 0.f, 0.f, yrg[0] / denom);
  for(auto &v : lms) v *= scale;
  return lms;
}
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
