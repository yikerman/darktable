/*
    This file is part of darktable,
    Copyright (C) 2017-2023 darktable developers.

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

#include "common/dttypes.h"
#include "develop/imageop.h"
#include "halide/runtime.h"

typedef struct dt_iop_border_positions_t
{
  dt_iop_roi_t image; // placed image on the canvas, independent of the requested window
  dt_iop_roi_t input; // upstream window in image coordinates
  int gap, outer, right, bottom;
} dt_iop_border_positions_t;

dt_iop_border_positions_t dt_iop_border_layout(const dt_dev_pixelpipe_iop_t *piece,
                                               const dt_iop_roi_t *out,
                                               float pos_h, float pos_v,
                                               float frame_size, float frame_offset);

void dt_iop_border_transform(const dt_iop_border_positions_t *binfo, gboolean back,
                             float *points, size_t count);

int dt_iop_border_process(const dt_halide_call_t *call, const dt_iop_border_positions_t *binfo,
                          const float *color, const float *frame_color);

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
