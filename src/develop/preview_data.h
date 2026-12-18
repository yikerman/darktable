/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    darktable is free software: you can redistribute it and/or modify
    it under the terms of the GNU Lesser General Public License as published by
    the Free Software Foundation, either version 3 of the License, or
    (at your option) any later version.

    darktable is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU Lesser General Public License for more details.

    You should have received a copy of the GNU Lesser General Public License
    along with darktable.  If not, see <http://www.gnu.org/licenses/>.
*/

#pragma once

#include "develop/pixelpipe_hb.h"

G_BEGIN_DECLS

// the producer, an accepted frame and GTK can each hold the same immutable value
typedef struct dt_dev_readout_t
{
  dt_iop_module_t *module;
  dt_hash_t hash;
  int frame_width, frame_height;
  int iop_order;
  dt_iop_roi_t roi;
  size_t width, height, components;
  GBytes *value;
} dt_dev_readout_t;

typedef struct dt_preview_data_t
{
  dt_iop_module_t *module;
  void (*changed)(dt_iop_module_t *module);
  int frame_width, frame_height;
  int iop_order;
  dt_iop_roi_t roi;
  const float *buf;
  size_t width, height, components;
  GBytes *value;
} dt_preview_data_t;

// measure runs on the preview worker. GTK applies the owned result only
// for the same request, module settings, image and accepted frame
typedef GBytes *(*dt_preview_measure_t)(const dt_dev_pixelpipe_iop_t *piece, dt_halide_buffer_t *image,
                                        const dt_iop_params_t *params, const void *request);
typedef void (*dt_preview_apply_t)(dt_iop_module_t *module, const void *request, GBytes *result);

void dt_preview_request_measurement(dt_iop_module_t *module, gboolean output,
                                    const void *request, size_t size,
                                    dt_preview_measure_t measure, dt_preview_apply_t apply);
void dt_preview_cancel_measurement(dt_iop_module_t *module);

typedef int (*dt_preview_adjust_t)(const dt_dev_pixelpipe_iop_t *piece, dt_halide_buffer_t *image,
                                   const int *box, int channel, dt_iop_params_t *params);

// map four normalized preview corners to the pixels seen by a measurement
void dt_preview_map_box(const dt_dev_pixelpipe_iop_t *piece, gboolean output,
                        const dt_pickerbox_t box, dt_pickerbox_t points);

// box contains opposite corners in preview pixels, or NULL for the whole input
void dt_preview_request_adjustment(dt_iop_module_t *module, const float *box, int channel,
                                   dt_preview_adjust_t adjust);

// GTK registers an output for the lifetime of the panel
void dt_preview_data_alloc(dt_preview_data_t *pd, dt_iop_module_t *module);
void dt_preview_data_free(dt_preview_data_t *pd);
void dt_preview_data_invalidate(dt_preview_data_t *pd);
gboolean dt_preview_data_is_fresh(const dt_preview_data_t *pd);
// map a normalized canvas point into an accepted spatial input plane
gboolean dt_preview_data_position(const dt_preview_data_t *pd, float x, float y, size_t *px, size_t *py);
gboolean dt_preview_data_get(const dt_preview_data_t *pd, size_t x, size_t y, size_t comp, float *value);

// transfers an aligned buffer to the current preview attempt
void dt_preview_data_record(dt_dev_pixelpipe_iop_t *piece, float *pixels,
                            size_t width, size_t height, size_t components);
dt_hash_t dt_dev_readout_key(const dt_dev_pixelpipe_iop_t *piece);
void dt_dev_readout_free(gpointer data);
void dt_preview_data_apply(dt_preview_data_t *pd, const dt_dev_readout_t *plane);

G_END_DECLS

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
