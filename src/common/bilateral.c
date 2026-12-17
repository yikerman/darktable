/*
    This file is part of darktable,
    Copyright (C) 2016-2026 darktable developers.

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

/** Note :
 * we use finite-math-only and fast-math because divisions by zero are manually avoided in the code
 * fp-contract=fast enables hardware-accelerated Fused Multiply-Add
**/
#if defined(__GNUC__)
#pragma GCC optimize("finite-math-only", "fp-contract=fast", "fast-math", "no-math-errno")
#endif

#include "common/bilateral.h"
#include "common/darktable.h" // for CLAMPS
#include <glib.h>
#include <math.h>

// These limits clamp away insane memory requirements.  They should reasonably faithfully represent the full
// precision though, so tiling will help reduce the memory footprint and export will look the same as darkroom
// mode (only 1mpix there).
#define DT_COMMON_BILATERAL_MAX_RES_S 3000
#define DT_COMMON_BILATERAL_MAX_RES_R 50

void dt_bilateral_grid_size(dt_bilateral_t *b,
                            const int width,
                            const int height,
                            const float L_range,
                            float sigma_s,
                            const float sigma_r)
{
  // Callers adjust sigma_s to account for image scaling to make the
  // bilateral filter scale-invariant.  As a result, if the user sets
  // a small enough value for sigma, we can get sigma_s substantially
  // below 1.0.  Values < 1 generate a bilateral grid with spatial
  // dimensions larger than the (scaled) image pixel dimensions; for
  // sigma_s < 0.5, there is at least one unused grid point between
  // any two used points, and thus the gaussian blur will have little
  // effect.  So we force sigma_s to be at least 0.5 to avoid an
  // excessively large grid.
  if(sigma_s < 0.5) sigma_s = 0.5;

  // compute an initial grid size, clamping away insanely large grids
  float _x = CLAMPS((int)roundf(width / sigma_s), 4, DT_COMMON_BILATERAL_MAX_RES_S);
  float _y = CLAMPS((int)roundf(height / sigma_s), 4, DT_COMMON_BILATERAL_MAX_RES_S);
  float _z = CLAMPS((int)roundf(L_range / sigma_r), 4, DT_COMMON_BILATERAL_MAX_RES_R);
  // If we clamped the X or Y dimensions, the sigma_s for that
  // dimension changes.  Since we need to use the same value in both
  // dimensions, compute the effective sigma_s for the grid.
  b->sigma_s = MAX(height / _y, width / _x);
  b->sigma_r = L_range / _z;
  // cache the reciprocals so that we can multiply instead of dividing to get a grid point
  b->sigma_s_inv = 1.0f / b->sigma_s;
  b->sigma_r_inv = 1.0f / b->sigma_r;
  // Compute the grid size in light of the actual adjusted values for
  // sigma_s and sigma_r
  b->size_x = (int)ceilf(width * b->sigma_s_inv) + 1;
  b->size_y = (int)ceilf(height * b->sigma_s_inv) + 1;
  b->size_z = (int)ceilf(L_range * b->sigma_r_inv) + 1;
}

#undef DT_COMMON_BILATERAL_MAX_RES_S
#undef DT_COMMON_BILATERAL_MAX_RES_R

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
