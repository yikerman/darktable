/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "common/color_picker.h"
#include "develop/develop.h"
#include "develop/imageop.h"
#include "develop/pixelpipe_hb.h"
#include "develop/preview_data.h"
#include "libs/scopes.h"

G_BEGIN_DECLS

// what the GUI asks a render to measure, and the answers on their way back.
// GTK captures a request, the worker fills the observations of one frame and
// GTK applies them. This header is for the pixelpipe only

// each consumer holds a reference to the same samples, including any device copy
typedef struct dt_pipe_pixels_t
{
  dt_halide_buffer_t *pixels;
  dt_iop_buffer_dsc_t format;
} dt_pipe_pixels_t;

typedef struct dt_dev_measurements_t
{
  dt_atomic_int refs;
  const dt_iop_color_picker_t *picker; // identity only
  dt_iop_module_t *module;
  dt_iop_colorspace_type_t cst;
  gboolean restricted;
  dt_scope_request_t scope;
  GSList *readouts; // module identities only
  GSList *queries;
  unsigned int count;
  dt_picker_selection_t samples[];
} dt_dev_measurements_t;

typedef struct dt_dev_observations_t
{
  dt_dev_measurements_t *request;
  GSList *histograms;
  GSList *results;
  GHashTable *answers;
  dt_picker_result_t *colors;
  dt_scope_result_t scope;
  lib_colorpicker_stats input, output;
  gboolean picked;
} dt_dev_observations_t;

typedef struct dt_preview_query_t
{
  dt_iop_module_t *module;
  dt_imgid_t image;
  gboolean output;
  dt_preview_measure_t measure;
  dt_preview_apply_t apply;
  const dt_iop_params_t *params;
  unsigned char request[] DT_ALIGNED_ARRAY;
} dt_preview_query_t;

/** reference the latest request, or NULL */
dt_dev_measurements_t *dt_dev_measurements_get(dt_dev_pixelpipe_t *pipe);
void dt_dev_measurements_release(dt_dev_measurements_t *request);

/** collect the answers to a request, or NULL without one */
dt_dev_observations_t *dt_dev_observations_new(dt_dev_measurements_t *request);
void dt_dev_observations_free(dt_dev_observations_t *obs);
const dt_preview_query_t *dt_dev_observations_query(const dt_dev_observations_t *obs,
                                                    const dt_iop_module_t *module);

dt_hash_t dt_dev_piece_histogram_key(dt_dev_pixelpipe_iop_t *piece);
/** update the piece's own histogram of its input if the plan needs it */
gboolean dt_dev_piece_collect_histogram(dt_dev_pixelpipe_iop_t *piece, const dt_pipe_pixels_t *image,
                                        gboolean *collected);
/** copy that histogram for GTK */
void dt_dev_observations_save_histogram(dt_dev_observations_t *obs, const dt_dev_pixelpipe_iop_t *piece);
/** answer the module's query on its input or output, if it has one */
gboolean dt_dev_observations_measure(dt_dev_pixelpipe_iop_t *piece, const dt_pipe_pixels_t *image,
                                     gboolean output, dt_dev_observations_t *obs);
gboolean dt_dev_observations_pick(dt_dev_observations_t *obs, const dt_dev_pixelpipe_iop_t *piece,
                                  const dt_pipe_pixels_t *input, const dt_pipe_pixels_t *output);
/** measure the samples and the scopes on the pixels before the display encoding */
void dt_dev_observations_measure_preview(dt_dev_observations_t *obs, dt_develop_t *dev,
                                         const dt_dev_pixelpipe_iop_t *piece, const dt_iop_buffer_dsc_t *dsc,
                                         const dt_iop_roi_t *roi, const float *pixels, const float *inks);

G_END_DECLS
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
