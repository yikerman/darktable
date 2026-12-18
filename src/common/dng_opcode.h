/*
    This file is part of darktable,
    Copyright (C) 2011-2023 darktable developers.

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

#include <stdint.h>
#include "image.h"
#include "halide/runtime.h"

G_BEGIN_DECLS

typedef struct dt_dng_gain_map_t
{
  uint64_t hash;
  uint32_t top;
  uint32_t left;
  uint32_t bottom;
  uint32_t right;
  uint32_t plane;
  uint32_t planes;
  uint32_t row_pitch;
  uint32_t col_pitch;
  uint32_t map_points_v;
  uint32_t map_points_h;
  double map_spacing_v;
  double map_spacing_h;
  double map_origin_v;
  double map_origin_h;
  uint32_t map_planes;
  int refs;
  float map_gain[];
} dt_dng_gain_map_t;

void dt_dng_opcode_process_opcode_list_2(uint8_t *buf, uint32_t size, dt_image_t *img);
void dt_dng_opcode_process_opcode_list_3(uint8_t *buf, uint32_t size, dt_image_t *img);

// each worker owns its Halide view of the immutable map
typedef struct dt_dng_gain_t
{
  dt_dng_gain_map_t *map;
  dt_halide_buffer_t *samples;
} dt_dng_gain_t;

void dt_dng_clear_gain_maps(dt_image_t *img);
void dt_dng_bind_gain(dt_dng_gain_t *input, dt_dng_gain_map_t *map);

// OpcodeList3 applies to demosaiced RGB, including linear DNGs
void dt_dng_bind_gain_opcode3(dt_dng_gain_t *input, const dt_image_t *img);

/* multiply the GainMap into 4-channel float data on the input grid

   The caller supplies the geometry explicitly rather than passing a roi,
   because the two callers do not derive it the same way. x0/y0 are the full
   resolution raw sensor coordinates of output pixel (0,0), including whatever
   crop rawprepare applied, and step is how many raw pixels one output pixel
   spans. Deriving these from roi_out alone is wrong in demosaic: the resample
   that produces its output starts at roi_in's origin, which differs
   from roi_out->x / roi_out->scale by the integer truncation in
   demosaic's modify_roi_in. */
int dt_dng_gain_map_apply_halide(const dt_dng_gain_t *gain,
                                  const dt_image_t *img,
                                  const dt_halide_call_t *call,
                                  const float x0,
                                  const float y0,
                                  const float step);

G_END_DECLS

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
