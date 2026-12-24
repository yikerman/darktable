/*
 * HDR transfer functions for the CPU color pipeline. The OpenCL counterpart
 * is data/kernels/hdr_transfer.h; keep both files in sync.
 * Copyright (C) 2026 darktable developers.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once

#include "common/math.h"

#include "common/hdr-transfer-constants.h"

static inline float dt_hdr_pq_decode(const float signal)
{
  const float e = CLIP(signal);
  /*
   * p = e^(1/M2) lies in [C1, 1] and a float holds it to 3e-8. Both p - C1
   * (0 at black) and C2 - C3 p (0.16 at signal 1, from C3 p = 18.7) cancel,
   * and the final power 1/M1 = 6.3 amplifies what is left. Take
   * x = p / s - 1 from expm1() instead: s = 1 in general, s = C1 near black,
   * where e / C1^M2 - 1 comes from an fma with the split scale. With
   * C2 - C3 = 1 - C1:
   *   s = 1:   n = (1 - C1) + x   d = (1 - C1) - C3 x
   *   s = C1:  n = C1 x           d = (C2 - C3 C1) - C3 C1 x
   * The -0.5 keeps log1p() finite; signals below half of black decode to 0.
   */
  const int dark = e < DT_HDR_PQ_DARK_SIGNAL;
  const float l = dark
    ? log1pf(fmaxf(fmaf(e, DT_HDR_PQ_BLACK_SCALE, -1.0f) + e * DT_HDR_PQ_BLACK_SCALE_LO, -0.5f))
    : logf(e);
  const float x = expm1f(l * DT_HDR_PQ_INV_M2);
  const float n = fmaxf(dark ? DT_HDR_PQ_C1 * x : DT_HDR_PQ_1_MINUS_C1 + x, 0.0f);
  const float d = dark ? DT_HDR_PQ_C2_MINUS_C3_C1 - DT_HDR_PQ_C3_C1 * x
                       : DT_HDR_PQ_1_MINUS_C1 - DT_HDR_PQ_C3 * x;
  return DT_HDR_PQ_PEAK_SCALE * powf(n / d, DT_HDR_PQ_INV_M1);
}

static inline float dt_hdr_pq_encode(const float linear)
{
  const float l = CLIP(linear * DT_HDR_PQ_WHITE_SCALE);
  const float p = powf(l, DT_HDR_PQ_M1);
  return powf((DT_HDR_PQ_C1 + DT_HDR_PQ_C2 * p)
                   / (1.0f + DT_HDR_PQ_C3 * p), DT_HDR_PQ_M2);
}

static inline float dt_hdr_hlg_decode(const float signal)
{
  const float e = CLIP(signal);
  return e <= 0.5f ? e * e / 3.0f
    : (expf((e - DT_HDR_HLG_C) / DT_HDR_HLG_A) + DT_HDR_HLG_B) / 12.0f;
}

static inline float dt_hdr_hlg_encode(const float scene)
{
  const float e = fmaxf(scene, 0.0f);
  return fminf(e <= DT_HDR_HLG_SCENE_KNEE ? sqrtf(3.0f * e)
    : DT_HDR_HLG_A * logf(12.0f * e - DT_HDR_HLG_B) + DT_HDR_HLG_C, 1.0f);
}

static inline float dt_hdr_hlg_luminance(const float rgb[3], const int transfer)
{
  /* D65 luminance coefficients, before chromatic adaptation to D50. */
  return transfer == DT_HDR_HLG_P3
    ? 0.22897456f * rgb[0] + 0.69173852f * rgb[1] + 0.07928691f * rgb[2]
    : 0.2627f * rgb[0] + 0.6780f * rgb[1] + 0.0593f * rgb[2];
}

/* takes display light of luminance y to HLG scene light: the inverse of
   the BT.2100 OOTF */
static inline float dt_hdr_hlg_scene_scale(const float y)
{
  return y > 0.0f ? DT_HDR_HLG_SCENE_WHITE * powf(y, DT_HDR_HLG_INV_GAMMA_M1) : 0.0f;
}

static inline void dt_hdr_decode(dt_aligned_pixel_t rgb, const int transfer)
{
  if(transfer == DT_HDR_PQ)
  {
    for_three_channels(c) rgb[c] = dt_hdr_pq_decode(rgb[c]);
  }
  else if(transfer != DT_HDR_NONE)
  {
    for_three_channels(c) rgb[c] = dt_hdr_hlg_decode(rgb[c]);
    const float y = dt_hdr_hlg_luminance(rgb, transfer);
    const float scale = DT_HDR_HLG_PEAK_SCALE * powf(y, DT_HDR_HLG_GAMMA_M1);
    for_three_channels(c) rgb[c] *= scale;
  }
}

static inline void dt_hdr_encode(dt_aligned_pixel_t rgb, const int transfer)
{
  if(transfer == DT_HDR_PQ)
  {
    for_three_channels(c) rgb[c] = dt_hdr_pq_encode(rgb[c]);
  }
  else if(transfer != DT_HDR_NONE)
  {
    dt_vector_clipneg(rgb);
    const float scale = dt_hdr_hlg_scene_scale(dt_hdr_hlg_luminance(rgb, transfer));
    for_three_channels(c) rgb[c] = dt_hdr_hlg_encode(rgb[c] * scale);
  }
}
