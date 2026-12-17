/*
  This file is part of darktable,
  Copyright (C) 2020-2026 darktable developers.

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
#include "develop/imageop.h"
#include "develop/imageop_gui.h"
#include "develop/tiling.h"
#include "gui/gtk.h"
#include "halide/filters.h"
#include "iop/iop_api.h"

#include <gtk/gtk.h>
#include <math.h>

DT_MODULE_INTROSPECTION(1, dt_iop_censorize_params_t)

typedef struct dt_iop_censorize_params_t
{
  float radius_1;              // $MIN: 0.0 $MAX: 500.0 $DEFAULT: 0.0 $DESCRIPTION: "input blur radius"
  float pixelate;              // $MIN: 0.0 $MAX: 500.0 $DEFAULT: 0.0 $DESCRIPTION: "pixelization radius"
  float radius_2;              // $MIN: 0.0 $MAX: 500.0 $DEFAULT: 0.0 $DESCRIPTION: "output blur radius"
  float noise;                 // $MIN: 0.0 $MAX: 1.0   $DEFAULT: 0.0 $DESCRIPTION: "noise level"
} dt_iop_censorize_params_t;


typedef struct dt_iop_censorize_gui_data_t
{
  GtkWidget *radius_1;
  GtkWidget *pixelate;
  GtkWidget *radius_2;
  GtkWidget *noise;
} dt_iop_censorize_gui_data_t;

const char *name()
{
  return _("censorize");
}

const char **description(dt_iop_module_t *self)
{
  return dt_iop_set_description(self, _("censorize license plates and body parts for privacy"),
                                      _("creative"),
                                      _("linear or non-linear, RGB, scene-referred"),
                                      _("frequential, RGB"),
                                      _("special, RGB, scene-referred"));
}

int flags()
{
  return IOP_FLAGS_INCLUDE_IN_STYLES | IOP_FLAGS_SUPPORTS_BLENDING | IOP_FLAGS_ALLOW_TILING;
}

int default_group()
{
  return IOP_GROUP_EFFECT | IOP_GROUP_EFFECTS;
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
  const dt_iop_censorize_params_t *const p = (const dt_iop_censorize_params_t *)params;
  *(dt_iop_censorize_params_t *)piece->data = *p;
  // the recursive filters start at both ends of each row and column
  piece->region = p->radius_1 > 0.f || p->radius_2 > 0.f ? DT_DEV_REGION_WHOLE
                : p->pixelate > 0.f ? DT_DEV_REGION_WINDOW : DT_DEV_REGION_POINTWISE;
  // block boundaries and noise seeds stay fixed across windows
  piece->resolved = &piece->plan.domain;
  piece->resolved_size = p->pixelate > 0.f || p->noise > 0.f ? sizeof(piece->plan.domain) : 0;
}

static int _pixel_radius(const dt_dev_pixelpipe_iop_t *piece, const float scale)
{
  const dt_iop_censorize_params_t *const p = piece->data;
  return p->pixelate * scale / piece->iscale;
}

void modify_roi_in(dt_iop_module_t *self, dt_dev_pixelpipe_iop_t *piece,
                   const dt_iop_roi_t *roi_out, dt_iop_roi_t *roi_in)
{
  *roi_in = dt_iop_window_input(piece, roi_out, 2 * _pixel_radius(piece, roi_out->scale));
}

void tiling_callback(dt_iop_module_t *self, dt_dev_pixelpipe_iop_t *piece,
                     const dt_iop_roi_t *roi_in, const dt_iop_roi_t *roi_out,
                     dt_develop_tiling_t *tiling)
{
  default_tiling_callback(self, piece, roi_in, roi_out, tiling);
  const dt_iop_censorize_params_t *const p = piece->data;
  if(piece->region == DT_DEV_REGION_WHOLE)
    tiling->factor += 4.f; // two directions per axis
  if(p->radius_2 > 0.f && (p->radius_1 > 0.f || _pixel_radius(piece, roi_in->scale)))
    tiling->factor += 1.f;
  tiling->factor_cl = tiling->factor;
}

static int _pass(const dt_halide_call_t *call, const dt_iop_roi_t *domain,
                 const float sigma, const int radius, const float noise)
{
  if(sigma == 0.f)
    return call->backend->censorize(call->input, domain->x, domain->y, radius, noise, call->output);

  const dt_halide_gaussian_t g = dt_halide_gaussian(sigma, DT_IOP_GAUSSIAN_ZERO);
  return call->backend->censorize_blur(call->input, domain->x, domain->y, radius, noise,
                                      DT_HALIDE_GAUSSIAN(g), call->output);
}

int process_halide(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  const dt_iop_censorize_params_t *const p = piece->data;
  const dt_iop_roi_t *const domain = &piece->plan.domain;
  const float scale = piece->processed_roi_in.scale;
  const float sigma_1 = p->radius_1 * scale / piece->iscale;
  const float sigma_2 = p->radius_2 * scale / piece->iscale;
  const int radius = _pixel_radius(piece, scale);
  const float noise = p->noise / fmaxf(piece->iscale / scale, 1.f);
  if(sigma_2 == 0.f)
    return _pass(call, domain, sigma_1, radius, noise);
  if(sigma_1 == 0.f && !radius)
    return _pass(call, domain, sigma_2, 0, noise);

  dt_halide_buffer_t *const temp = dt_halide_alloc(call->backend, domain);
  if(!temp) return halide_error_code_out_of_memory;
  const dt_halide_call_t first = { call->backend, call->input, &temp->buffer };
  const dt_halide_call_t last = { call->backend, &temp->buffer, call->output };
  int err = _pass(&first, domain, sigma_1, radius, 0.f);
  if(!err) err = _pass(&last, domain, sigma_2, 0, noise);
  dt_halide_free(temp);
  return err;
}

void gui_init(dt_iop_module_t *self)
{
  dt_iop_censorize_gui_data_t *g = IOP_GUI_ALLOC(censorize);

  g->radius_1 = dt_bauhaus_slider_from_params(self, "radius_1");

  g->pixelate = dt_bauhaus_slider_from_params(self, "pixelate");

  g->radius_2 = dt_bauhaus_slider_from_params(self, "radius_2");

  g->noise = dt_bauhaus_slider_from_params(self, "noise");

  gtk_widget_set_tooltip_text(g->radius_1, _("radius of gaussian blur before pixelization"));
  gtk_widget_set_tooltip_text(g->radius_2, _("radius of gaussian blur after pixelization"));
  gtk_widget_set_tooltip_text(g->pixelate, _("radius of the intermediate pixelization"));
  gtk_widget_set_tooltip_text(g->noise, _("amount of noise to add at the end"));
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
