/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "color.h"
#include "core/hdr-transfer-constants.h"

namespace dt
{
inline Halide::Expr
hlg_luminance (const RGB &v, Halide::Expr transfer)
{
  return Halide::select (transfer == DT_HDR_HLG_P3,
                         .22897456f * v[0] + .69173852f * v[1]
                             + .07928691f * v[2],
                         .2627f * v[0] + .6780f * v[1] + .0593f * v[2]);
}

// scale to the linear domain that each transfer function clips to [0,1]
inline Halide::Expr
hdr_scale (const RGB &v, Halide::Expr transfer)
{
  using namespace Halide;
  const Expr y = hlg_luminance (
      { max (v[0], 0.f), max (v[1], 0.f), max (v[2], 0.f) }, transfer);
  return select (transfer == DT_HDR_PQ, DT_HDR_PQ_WHITE_SCALE, y > 0.f,
                 DT_HDR_HLG_SCENE_WHITE * pow (y, DT_HDR_HLG_INV_GAMMA_M1),
                 0.f);
}

inline RGB
encode_hdr (const RGB &v, Halide::Expr transfer)
{
  using namespace Halide;
  const Expr scale = hdr_scale (v, transfer);
  RGB result;
  for (int c = 0; c < 3; c++)
    {
      const Expr scene = clamp (v[c] * scale, 0.f, 1.f);
      const Expr p = pow (scene, DT_HDR_PQ_M1);
      const Expr pq
          = pow ((DT_HDR_PQ_C1 + DT_HDR_PQ_C2 * p) / (1.f + DT_HDR_PQ_C3 * p),
                 DT_HDR_PQ_M2);
      const Expr hlg = select (
          scene <= DT_HDR_HLG_SCENE_KNEE, sqrt (3.f * scene),
          DT_HDR_HLG_A * log (12.f * scene - DT_HDR_HLG_B) + DT_HDR_HLG_C);
      result[c] = select (transfer == DT_HDR_NONE, v[c], transfer == DT_HDR_PQ,
                          pq, min (hlg, 1.f));
    }
  return result;
}

inline RGB
decode_hdr (const RGB &v, Halide::Expr transfer)
{
  using namespace Halide;
  RGB scene, pq;
  for (int c = 0; c < 3; c++)
    {
      const Expr e = clamp (v[c], 0.f, 1.f);
      scene[c] = select (
          e <= .5f, e * e / 3.f,
          (exp ((e - DT_HDR_HLG_C) / DT_HDR_HLG_A) + DT_HDR_HLG_B) / 12.f);
      const Expr p = pow (e, DT_HDR_PQ_INV_M2);
      const Expr x
          = max (p - DT_HDR_PQ_C1, 0.f) / (DT_HDR_PQ_C2 - DT_HDR_PQ_C3 * p);
      pq[c] = DT_HDR_PQ_PEAK_SCALE * pow (x, DT_HDR_PQ_INV_M1);
    }
  const Expr scale
      = DT_HDR_HLG_PEAK_SCALE
        * pow (hlg_luminance (scene, transfer), DT_HDR_HLG_GAMMA_M1);
  RGB result;
  for (int c = 0; c < 3; c++)
    result[c] = select (transfer == DT_HDR_NONE, v[c], transfer == DT_HDR_PQ,
                        pq[c], scene[c] * scale);
  return result;
}
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
