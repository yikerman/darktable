/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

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
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
