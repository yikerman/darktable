/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "common/iop_profile.h"
#include "halide/kernels.h"

typedef struct dt_halide_trc_t
{
  dt_halide_buffer_t *lut[3];
} dt_halide_trc_t;

static inline dt_halide_trc_t dt_halide_trc(const float *r, const float *g, const float *b, int length)
{
  return (dt_halide_trc_t){ .lut = { dt_halide_table(r, length), dt_halide_table(g, length),
                                      dt_halide_table(b, length) } };
}

static inline void dt_halide_trc_free(dt_halide_trc_t trc)
{
  for(int c = 0; c < 3; c++) dt_halide_free(trc.lut[c]);
}

static inline const float *dt_halide_luma_weights(const dt_iop_order_iccprofile_info_t *profile)
{
  // dt_camera_rgb_luminance in common/colorspaces_inline_conversions.h
  static const float camera[] = { .2225045f, .7168786f, .0606169f };
  return profile ? profile->matrix_in[1] : camera;
}

#define DT_HALIDE_RGB(v) (v)[0], (v)[1], (v)[2]
#define DT_HALIDE_TRC(t, coeff) &(t).lut[0]->buffer, &(t).lut[1]->buffer, &(t).lut[2]->buffer, \
                                DT_HALIDE_MATRIX(coeff)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
