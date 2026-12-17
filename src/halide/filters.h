/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "common/bilateral.h"
#include "common/gaussian.h"
#include "halide/kernels.h"

typedef struct dt_halide_gaussian_t
{
  float a0, a1, a2, a3, b1, b2, first, last;
} dt_halide_gaussian_t;

static inline dt_halide_gaussian_t dt_halide_gaussian(const float sigma, const dt_gaussian_order_t order)
{
  dt_halide_gaussian_t p;
  dt_gaussian_params(sigma, order, &p.a0, &p.a1, &p.a2, &p.a3, &p.b1, &p.b2, &p.first, &p.last);
  return p;
}

#define DT_HALIDE_GAUSSIAN(p) (p).a0, (p).a1, (p).a2, (p).a3, (p).b1, (p).b2, (p).first, (p).last

static inline int dt_halide_lab_blur(const dt_halide_call_t *call, const float sigma,
                                     const dt_gaussian_order_t order, const gboolean unbound,
                                     const gboolean bilateral, halide_buffer_t *base)
{
  if(bilateral)
  {
    const halide_dimension_t *const in = call->input->dim;
    dt_bilateral_t grid;
    dt_bilateral_grid_size(&grid, in[0].extent, in[1].extent, 100.f, sigma, 100.f);
    return call->backend->bilateral_grid(call->input, grid.size_x, grid.size_y, grid.size_z, grid.sigma_s,
                                         grid.sigma_s_inv, grid.sigma_r_inv, .04f * grid.sigma_r, FALSE, base);
  }

  const dt_halide_gaussian_t g = dt_halide_gaussian(sigma, order);
  return call->backend->gaussian_lab(call->input, DT_HALIDE_GAUSSIAN(g), unbound, base);
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
