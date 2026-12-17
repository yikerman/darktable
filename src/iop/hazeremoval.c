/*
    This file is part of darktable,
    Copyright (C) 2017-2026 darktable developers.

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

/*
    This module implements automatic single-image haze removal as
    described by K. He et al. in

    * Kaiming He, Jian Sun, and Xiaoou Tang, "Single Image Haze
      Removal Using Dark Channel Prior," IEEE Transactions on Pattern
      Analysis and Machine Intelligence, vol. 33, no. 12,
      pp. 2341-2353, Dec. 2011. DOI: 10.1109/TPAMI.2010.168

    * K. He, J. Sun, and X. Tang, "Guided Image Filtering," Lecture
      Notes in Computer Science, pp. 1-14, 2010. DOI:
      10.1007/978-3-642-15549-9_1
*/

#include "bauhaus/bauhaus.h"
#include "common/darktable.h"
#include "common/math.h"
#include "develop/imageop.h"
#include "develop/imageop_gui.h"
#include "develop/tiling.h"
#include "gui/gtk.h"
#include "gui/accelerators.h"
#include "halide/kernels.h"
#include "iop/iop_api.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

DT_MODULE_INTROSPECTION(3, dt_iop_hazeremoval_params_t)

typedef struct dt_iop_hazeremoval_params_t
{
  float strength; // $MIN: -1.0 $MAX: 1.0 $DEFAULT: 0.2
  float distance; // $MIN:  0.0 $MAX: 1.0 $DEFAULT: 0.2
  gboolean compatibility_mode; // $DEFAULT: FALSE
  gboolean adaptive; // $DEFAULT: TRUE
} dt_iop_hazeremoval_params_t;

typedef struct dt_iop_hazeremoval_gui_data_t
{
  GtkWidget *strength;
  GtkWidget *distance;
} dt_iop_hazeremoval_gui_data_t;

const char *name()
{
  return _("haze removal");
}


const char *aliases()
{
  return _("dehaze|defog|smoke|smog");
}

const char **description(dt_iop_module_t *self)
{
  return dt_iop_set_description(self, _("remove fog and atmospheric hazing from images"),
                                      _("corrective"),
                                      _("linear, RGB, scene-referred"),
                                      _("frequential, RGB"),
                                      _("linear, RGB, scene-referred"));
}

int flags()
{
  return IOP_FLAGS_INCLUDE_IN_STYLES | IOP_FLAGS_SUPPORTS_BLENDING;
}


int default_group()
{
  return IOP_GROUP_CORRECT | IOP_GROUP_TECHNICAL;
}


dt_iop_colorspace_type_t default_colorspace(dt_iop_module_t *self,
                                            dt_dev_pixelpipe_t *pipe,
                                            dt_dev_pixelpipe_iop_t *piece)
{
  return IOP_CS_RGB;
}


void commit_params(dt_iop_module_t *self, dt_iop_params_t *params, dt_dev_pixelpipe_t *pipe,
                   dt_dev_pixelpipe_iop_t *piece)
{
  piece->region = DT_DEV_REGION_WHOLE;
  *(dt_iop_hazeremoval_params_t *)piece->data = *(const dt_iop_hazeremoval_params_t *)params;
}

int legacy_params(dt_iop_module_t *self,
                  const void *const old_params,
                  const int old_version,
                  void **new_params,
                  int32_t *new_params_size,
                  int *new_version)
{
  if(old_version == 1)
  {
    typedef struct dt_iop_hazeremoval_params_v1_t
    {
      float strength;
      float distance;
    } dt_iop_hazeremoval_params_v1_t;
    const dt_iop_hazeremoval_params_v1_t *o = old_params;

    dt_iop_hazeremoval_params_t *n = malloc(sizeof(dt_iop_hazeremoval_params_t));
    memcpy(n, o, sizeof(dt_iop_hazeremoval_params_v1_t));

    n->compatibility_mode = TRUE;
    n->adaptive = FALSE;

    *new_params = n;
    *new_params_size = sizeof(dt_iop_hazeremoval_params_t);
    *new_version = 3;
    return 0;
  }

  if(old_version == 2)
  {
    typedef struct dt_iop_hazeremoval_params_v2_t
    {
      float strength;
      float distance;
      gboolean compatibility_mode;
    } dt_iop_hazeremoval_params_v2_t;
    const dt_iop_hazeremoval_params_v2_t *o = old_params;

    dt_iop_hazeremoval_params_t *n = malloc(sizeof(dt_iop_hazeremoval_params_t));
    memcpy(n, o, sizeof(dt_iop_hazeremoval_params_v2_t));

    n->adaptive = FALSE;
    *new_params = n;
    *new_params_size = sizeof(dt_iop_hazeremoval_params_t);
    *new_version = 3;
    return 0;
  }

  return 1;
}

void gui_changed(dt_iop_module_t *self,
                 GtkWidget *w,
                 void *previous)
{
  dt_iop_hazeremoval_params_t *p = self->params;
  if(w)
  {
    p->compatibility_mode = FALSE;
    p->adaptive = TRUE;
  }
}

void gui_init(dt_iop_module_t *self)
{
  dt_iop_hazeremoval_gui_data_t *g = IOP_GUI_ALLOC(hazeremoval);

  g->strength = dt_bauhaus_slider_from_params(self, N_("strength"));
  gtk_widget_set_tooltip_text(g->strength, _("amount of haze reduction"));

  g->distance = dt_bauhaus_slider_from_params(self, N_("distance"));
  dt_bauhaus_slider_set_digits(g->distance, 3);
  gtk_widget_set_tooltip_text(g->distance,
                              _("limit haze removal up to a specific spatial depth"));
}

static inline void _pointer_swap_f(float *a, float *b)
{
  float t = *a;
  *a = *b;
  *b = t;
}

// v1 histories use the midpoint as the pivot position even after partitioning.
// the resulting threshold depends on the original scan order
static float _legacy_quantile(float *values, const size_t count)
{
  float *first = values, *last = values + count;
  float *const nth = values + (size_t)(.95f * count);
  while(last > first + 1)
  {
    float *const middle = first + (last - first) / 2;
    float *const pivot = last - 1;
    if(*first >= *pivot) _pointer_swap_f(first, pivot);
    if(*first >= *middle) _pointer_swap_f(first, middle);
    if(*pivot >= *middle) _pointer_swap_f(pivot, middle);

    float *left = first;
    for(float *p = first; p != pivot; p++)
      if(*p < *pivot) _pointer_swap_f(p, left++);
    _pointer_swap_f(pivot, middle);
    if(nth == middle) break;
    if(nth < middle) last = middle;
    else first = middle + 1;
  }
  return *nth;
}

static int _legacy_analysis(const dt_halide_call_t *call, dt_halide_buffer_t *samples,
                            halide_buffer_t *atmosphere)
{
  const size_t count = (size_t)samples->shape[0].extent * samples->shape[1].extent;
  const gboolean device = dt_halide_on_device(call->backend);
  float *const values = dt_alloc_align_float(device ? 3 * count : count);
  if(!values) return halide_error_code_out_of_memory;
  float *const pair = device ? values + count : samples->storage;
  int err = device ? dt_halide_download(samples, pair) : 0;
  if(!err)
  {
    for(size_t i = 0; i < count; i++) values[i] = pair[2*i];
    const float haze = _legacy_quantile(values, count);
    size_t n = 0;
    for(size_t i = 0; i < count; i++)
      if(pair[2*i] >= haze) values[n++] = pair[2*i+1];
    const float brightness = _legacy_quantile(values, n);
    err = call->backend->haze_analysis_legacy(call->input, &samples->buffer, haze, brightness, atmosphere);
  }
  dt_free_align(values);
  return err;
}

int process_halide(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  const dt_iop_hazeremoval_params_t *const d = piece->data;
  const halide_dimension_t *const dim = call->input->dim;
  const dt_iop_roi_t roi = { dim[0].min, dim[1].min, dim[0].extent, dim[1].extent,
                             piece->processed_roi_in.scale };
  const float scale = d->adaptive ? CLIP(roi.scale / piece->iscale) : 1.f;
  const int radius = 2 + (int)ceilf(4.f * scale);
  const int guide_radius = 3 + (int)ceilf(6.f * scale);

  dt_halide_buffer_t *const samples = dt_halide_alloc_channels(call->backend, &roi, 2);
  if(!samples) return halide_error_code_out_of_memory;
  const dt_iop_roi_t point = { 0, 0, 1, 1, 1.f };
  dt_aligned_pixel_t result;
  dt_halide_buffer_t atmosphere;
  dt_halide_bind(&atmosphere, &point, result);
  int err = call->backend->haze_channels(call->input, radius, &samples->buffer);
  if(!err)
    err = d->compatibility_mode
      ? _legacy_analysis(call, samples, &atmosphere.buffer)
      : call->backend->haze_analysis(call->input, &samples->buffer, &atmosphere.buffer);
  dt_halide_free(samples);
  if(!err)
    err = call->backend->hazeremoval(call->input, &atmosphere.buffer, radius, guide_radius,
                                     d->strength, d->distance, call->output);

  const int debug = DT_DEBUG_PIPE | DT_DEBUG_VERBOSE;
  if(!err && (dt_pipe_is_preview(piece->pipe) || (darktable.unmuted & debug) == debug))
  {
    err = halide_copy_to_host(NULL, &atmosphere.buffer);
    if(!err)
    {
      dt_print_pipe(debug, "ambient data", piece->pipe, piece->module, DT_DEVICE_NONE,
                    &roi, &piece->processed_roi_out, "distance_max=%.4f A0=%.4f %.4f %.4f",
                    result[3], result[0], result[1], result[2]);
      if(dt_pipe_is_preview(piece->pipe) && result[3] <= 0.f)
        dt_control_log(_("haze removal could not calculate ambient light due to image content"));
    }
  }
  halide_device_free(NULL, &atmosphere.buffer);
  return err;
}

void tiling_callback(dt_iop_module_t *self, dt_dev_pixelpipe_iop_t *piece,
                     const dt_iop_roi_t *roi_in, const dt_iop_roi_t *roi_out,
                     dt_develop_tiling_t *tiling)
{
  default_tiling_callback(self, piece, roi_in, roi_out, tiling);
  // the guided filter holds the transmission, moments and largest scan together
  tiling->factor += (1.f + 13.f + 6.f) / 4.f;
  tiling->maxbuf = 6.f / 4.f;
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
