/* --------------------------------------------------------------------------
    This file is part of darktable,
    Copyright (C) 2012-2025 darktable developers.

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
* ------------------------------------------------------------------------*/

#pragma once

#include "halide/runtime.h"
#include "develop/pixelpipe.h"

G_BEGIN_DECLS

/** Available interpolations */
enum dt_interpolation_type
{
  DT_INTERPOLATION_FIRST = 0,                         /**< Helper for easy iteration on interpolators */
  DT_INTERPOLATION_BILINEAR = DT_INTERPOLATION_FIRST, /**< Bilinear interpolation (aka tent filter) */
  DT_INTERPOLATION_BICUBIC,                           /**< Bicubic interpolation (with -0.5 parameter) */
  DT_INTERPOLATION_LANCZOS2,                          /**< Lanczos interpolation (with 2 lobes) */
  DT_INTERPOLATION_LANCZOS3,                          /**< Lanczos interpolation (with 3 lobes) */
  DT_INTERPOLATION_LAST,                              /**< Helper for easy iteration on interpolators */
  DT_INTERPOLATION_USERPREF,
  DT_INTERPOLATION_USERPREF_WARP,
  DT_INTERPOLATION_DEFAULT = DT_INTERPOLATION_BILINEAR,
  DT_INTERPOLATION_DEFAULT_WARP = DT_INTERPOLATION_BICUBIC,
};

/** Interpolation function */
typedef void (*dt_interpolation_func)(float *taps,
                                       size_t num_taps,
                                       float width,
                                       float first_tap,
                                       float interval);

/** Interpolation structure */
typedef struct dt_interpolation_t
{
  enum dt_interpolation_type id;     /**< Id such as defined by the dt_interpolation_type */
  const char *name;                  /**< internal name  */
  size_t width;                      /**< Half width of its kernel support */
  dt_interpolation_func maketaps;    /**< Kernel function */
} dt_interpolation_t;

/** Get an interpolator from type
 * @param type Interpolator to search for
 * @return requested interpolator or default if not found (this function can't fail)
 */
const dt_interpolation_t *dt_interpolation_new(enum dt_interpolation_type type);

int dt_interpolation_projective_halide(const dt_interpolation_t *filter, const dt_halide_call_t *call,
                                       const float inverse[3][3], float cx, float cy, float scale);

// the grids fix the sampling origins and output scale, even for a tile of a larger image
int dt_interpolation_resample_halide(const dt_interpolation_t *itor, const dt_halide_call_t *call,
                                     const dt_iop_roi_t *input_grid, const dt_iop_roi_t *output_grid);

// decoded sources use the full image grid and may need linearization before filtering
int dt_interpolation_resample_source(const dt_interpolation_t *itor, const dt_halide_call_t *call,
                                     float scale, gboolean gamma);

void dt_interpolation_resample_roi_mask(const dt_interpolation_t *itor,
                                      float *out, const dt_iop_roi_t *const roi_out,
                                      const float *const in, const dt_iop_roi_t *const roi_in);

G_END_DECLS

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

