/*
    This file is part of darktable,
    Copyright (C) 2013-2026 darktable developers.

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

#include "bauhaus/bauhaus.h"
#include "common/darktable.h"
#include "develop/imageop.h"
#include "develop/imageop_gui.h"
#include "develop/tiling.h"
#include "gui/gtk.h"
#include "gui/accelerators.h"
#include "halide/filters.h"
#include "iop/iop_api.h"
#include <gtk/gtk.h>
#include <math.h>

DT_MODULE_INTROSPECTION(1, dt_iop_defringe_params_t)

typedef enum dt_iop_defringe_mode_t
{
  MODE_GLOBAL_AVERAGE = 0, // $DESCRIPTION: "global average (fast)"
  MODE_LOCAL_AVERAGE = 1,  // $DESCRIPTION: "local average (slow)"
  MODE_STATIC = 2          // $DESCRIPTION: "static threshold (fast)"
} dt_iop_defringe_mode_t;

typedef struct dt_iop_defringe_params_t
{
  float radius; // $MIN: 0.5 $MAX: 20.0 $DEFAULT: 4.0 $DESCRIPTION: "edge detection radius"
  float thresh; // $MIN: 0.5 $MAX: 128.0 $DEFAULT: 20.0 $DESCRIPTION: "threshold"
  dt_iop_defringe_mode_t op_mode; // $DEFAULT: MODE_GLOBAL_AVERAGE $DESCRIPTION: "operation mode"
} dt_iop_defringe_params_t;

typedef dt_iop_defringe_params_t dt_iop_defringe_data_t;

typedef struct dt_iop_defringe_gui_data_t
{
  GtkWidget *mode_select;
  GtkWidget *radius_scale;
  GtkWidget *thresh_scale;
} dt_iop_defringe_gui_data_t;

const char *name()
{
  return _("defringe");
}

const char *aliases()
{
  return _("chromatic aberrations");
}

const char **description(dt_iop_module_t *self)
{
  return dt_iop_set_description(self, _("attenuate chromatic aberration by desaturating edges"),
                                      _("corrective"),
                                      _("linear or non-linear, Lab, display-referred"),
                                      _("non-linear, Lab"),
                                      _("non-linear, Lab, display-referred"));
}

int default_group()
{
  return IOP_GROUP_CORRECT | IOP_GROUP_TECHNICAL | IOP_FLAGS_DEPRECATED;
}

int flags()
{
  // a second instance might help to reduce artifacts when thick fringe needs to be removed
  return IOP_FLAGS_SUPPORTS_BLENDING;
}

const char *deprecated_msg()
{
  return _("this module is deprecated. please use the chromatic aberration module instead.");
}

dt_iop_colorspace_type_t default_colorspace(dt_iop_module_t *self,
                                            dt_dev_pixelpipe_t *pipe,
                                            dt_dev_pixelpipe_iop_t *piece)
{
  return IOP_CS_LAB;
}

void commit_params(dt_iop_module_t *self, dt_iop_params_t *params, dt_dev_pixelpipe_t *pipe,
                   dt_dev_pixelpipe_iop_t *piece)
{
  *(dt_iop_defringe_data_t *)piece->data = *(const dt_iop_defringe_params_t *)params;
  // even the static threshold depends on the endpoints of the recursive Gaussian
  piece->region = DT_DEV_REGION_WHOLE;
}

void tiling_callback(dt_iop_module_t *self, dt_dev_pixelpipe_iop_t *piece,
                     const dt_iop_roi_t *roi_in, const dt_iop_roi_t *roi_out,
                     dt_develop_tiling_t *tiling)
{
  default_tiling_callback(self, piece, roi_in, roi_out, tiling);
  tiling->factor += 2.f; // two directions per axis for both chroma channels
  tiling->factor_cl = tiling->factor;
}

static void _lattice(float *offsets, const int samples, const int next, const float span)
{
  const float step = (float)next / samples;
  for(int i = 0; i < samples; ++i)
  {
    const float x = (float)i / samples;
    const float y = i * step;
    offsets[2*i] = roundf(x * span - .5f * span);
    offsets[2*i+1] = roundf((y - floorf(y)) * span - .5f * span);
  }
}

int process_halide(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  const dt_iop_defringe_data_t *const d = piece->data;
  const float sigma = fmaxf(.1f, fabsf(d->radius)) * piece->processed_roi_in.scale / piece->iscale;
  const int radius = 2 * (int)ceilf(sigma);
  if(call->input->dim[0].extent <= 2 * radius || call->input->dim[1].extent <= 2 * radius)
    return call->backend->copy_window(call->input, 0, 0, call->output);

  // the two lattices have consecutive Fibonacci sizes, so their union fits in the next one
  enum { max_samples = 233 };
  static const int fib[] = { 8, 13, 21, 34, 55, 89, 144, max_samples };
  int k = 1;
  while(k < G_N_ELEMENTS(fib) - 2 && fib[k] < radius * radius) ++k;
  const int neighbors = fib[k-1], samples = fib[k];
  float offsets[2 * max_samples];
  _lattice(offsets, neighbors, samples, MAX(radius, 3));
  _lattice(offsets + 2 * neighbors, samples, fib[k+1], 24 + 4 * radius);

  const dt_halide_gaussian_t gaussian = dt_halide_gaussian(sigma, DT_IOP_GAUSSIAN_ONE);
  dt_halide_buffer_t *const table = dt_halide_table(offsets, 2 * (neighbors + samples));
  const int err = call->backend->defringe(call->input, &table->buffer, neighbors, d->op_mode, d->thresh,
                                          DT_HALIDE_GAUSSIAN(gaussian), call->output);
  dt_halide_free(table);
  return err;
}

void gui_init(dt_iop_module_t *self)
{
  dt_iop_defringe_gui_data_t *g = IOP_GUI_ALLOC(defringe);

  g->mode_select = dt_bauhaus_combobox_from_params(self, "op_mode");
  gtk_widget_set_tooltip_text(g->mode_select,
      _("method for color protection:\n - global average: fast, might show slightly wrong previews in high "
        "magnification; might sometimes protect saturation too much or too low in comparison to local "
        "average\n - local average: slower, might protect saturation better than global average by using "
        "near pixels as color reference, so it can still allow for more desaturation where required\n - "
        "static: fast, only uses the threshold as a static limit"));

  g->radius_scale = dt_bauhaus_slider_from_params(self, "radius");
  gtk_widget_set_tooltip_text(g->radius_scale, _("radius for detecting fringe"));

  g->thresh_scale = dt_bauhaus_slider_from_params(self, "thresh");
  gtk_widget_set_tooltip_text(g->thresh_scale, _("threshold for defringe, higher values mean less defringing"));
}

void gui_update(dt_iop_module_t *self)
{
  dt_iop_defringe_gui_data_t *g = self->gui_data;
  dt_iop_defringe_params_t *p = self->params;
  dt_bauhaus_combobox_set(g->mode_select, p->op_mode);
  dt_bauhaus_slider_set(g->radius_scale, p->radius);
  dt_bauhaus_slider_set(g->thresh_scale, p->thresh);
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

