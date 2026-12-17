/*
    This file is part of darktable,
    Copyright (C) 2012-2026 darktable developers.

    darktable is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 3 of the License, or
    (at your option) any later version.

    darktable is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with darktable.  If not, see <http://www.gnu.org/licenses/>.
*/

#pragma once

#include <math.h>

typedef enum dt_gaussian_order_t
{
  DT_IOP_GAUSSIAN_ZERO = 0, // $DESCRIPTION: "order 0"
  DT_IOP_GAUSSIAN_ONE = 1,  // $DESCRIPTION: "order 1"
  DT_IOP_GAUSSIAN_TWO = 2   // $DESCRIPTION: "order 2"
} dt_gaussian_order_t;


static inline void dt_gaussian_params(const float sigma,
                                      dt_gaussian_order_t order,
                                      float *a0,
                                      float *a1,
                                      float *a2,
                                      float *a3,
                                      float *b1,
                                      float *b2,
                                      float *coefp,
                                      float *coefn)
{
  const float alpha = 1.695f / sigma;
  const float ema = expf(-alpha);
  const float ema2 = expf(-2.0f * alpha);
  *b1 = -2.0f * ema;
  *b2 = ema2;
  *a0 = 0.0f;
  *a1 = 0.0f;
  *a2 = 0.0f;
  *a3 = 0.0f;
  *coefp = 0.0f;
  *coefn = 0.0f;

  switch(order)
  {
    default:
    case DT_IOP_GAUSSIAN_ZERO:
    {
      const float k = (1.0f - ema) * (1.0f - ema) / (1.0f + (2.0f * alpha * ema) - ema2);
      *a0 = k;
      *a1 = k * (alpha - 1.0f) * ema;
      *a2 = k * (alpha + 1.0f) * ema;
      *a3 = -k * ema2;
    }
    break;

    case DT_IOP_GAUSSIAN_ONE:
    {
      *a0 = (1.0f - ema) * (1.0f - ema);
      *a1 = 0.0f;
      *a2 = -*a0;
      *a3 = 0.0f;
    }
    break;

    case DT_IOP_GAUSSIAN_TWO:
    {
      const float k = -(ema2 - 1.0f) / (2.0f * alpha * ema);
      float kn = -2.0f * (-1.0f + (3.0f * ema) - (3.0f * ema * ema) + (ema * ema * ema));
      kn /= ((3.0f * ema) + 1.0f + (3.0f * ema * ema) + (ema * ema * ema));
      *a0 = kn;
      *a1 = -kn * (1.0f + (k * alpha)) * ema;
      *a2 = kn * (1.0f - (k * alpha)) * ema;
      *a3 = -kn * ema2;
    }
  }

  *coefp = (*a0 + *a1) / (1.0f + *b1 + *b2);
  *coefn = (*a2 + *a3) / (1.0f + *b1 + *b2);
}

/** Young-van Vliet order-3 recursive Gaussian coefficients for `sigma`.
 *
 * out[0] is the input weight and out[1..3] the feedback taps, so one pass is
 *   y[n] = out[0]*x[n] + out[1]*y[n-1] + out[2]*y[n-2] + out[3]*y[n-3]
 * run forwards then backwards, along each axis in turn. Cost per pixel does
 * not depend on sigma, which is what makes it worth having next to the
 * box-blur approximations above once the radius grows.
 *
 * The caller owns any limit on sigma: the recursion is stable across the range
 * but its accuracy falls away at very small sigma, where a direct convolution
 * with dt_gaussian_kernel_1d() is both faster and exact. */
void dt_gaussian_yvv_coeffs(const float sigma,
                            float out[4]);

/** Normalised 1D Gaussian kernel for `sigma`, written to `kernel`.
 *
 * Returns the radius, so the kernel occupies 2*radius+1 entries and its centre
 * is at kernel[radius]. The radius is 3 sigma rounded, clamped to at least 1
 * and at most `max_radius`, so `kernel` must hold 2*max_radius+1 floats. */
int dt_gaussian_kernel_1d(const float sigma,
                          float *const kernel,
                          const int max_radius);

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

