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

#include "bauhaus/bauhaus.h"
#include "common/bilateral.h"
#include "common/math.h"
#include "develop/develop.h"
#include "develop/imageop.h"
#include "develop/imageop_gui.h"
#include "gui/accelerators.h"
#include "gui/gtk.h"
#include "halide/kernels.h"
#include "iop/iop_api.h"

#include <stdlib.h>
#include <string.h>
#include <gtk/gtk.h>

DT_MODULE_INTROSPECTION(3, dt_iop_global_tonemap_params_t)

typedef enum _iop_operator_t
{
  OPERATOR_REINHARD, // $DESCRIPTION: "reinhard"
  OPERATOR_FILMIC,   // $DESCRIPTION: "filmic"
  OPERATOR_DRAGO     // $DESCRIPTION: "drago"
} _iop_operator_t;

typedef struct dt_iop_global_tonemap_params_t
{
  _iop_operator_t operator; // $DEFAULT: OPERATOR_DRAGO
  struct
  {
    float bias;      // $MIN: 0.5 $MAX: 1 $DEFAULT: 0.85 $DESCRIPTION: "bias"
    float max_light; // cd/m2 $MIN: 1 $MAX: 500 $DEFAULT: 100.0 $DESCRIPTION: "target"
  } drago;
  float detail; // $MIN: -1.0 $MAX: 1.0 $DEFAULT: 0.0
} dt_iop_global_tonemap_params_t;

typedef struct dt_iop_global_tonemap_data_t
{
  _iop_operator_t operator;
  float bias_power, max_light, detail;
} dt_iop_global_tonemap_data_t;

typedef struct dt_iop_global_tonemap_gui_data_t
{
  GtkWidget *operator;
  struct
  {
    GtkWidget *bias;
    GtkWidget *max_light;
  } drago;
  GtkWidget *detail;
} dt_iop_global_tonemap_gui_data_t;

const char *name()
{
  return _("global tonemap");
}

const char *deprecated_msg()
{
  return _("this module is deprecated. please use the filmic rgb module instead.");
}

int flags()
{
  return IOP_FLAGS_INCLUDE_IN_STYLES | IOP_FLAGS_SUPPORTS_BLENDING | IOP_FLAGS_ALLOW_TILING | IOP_FLAGS_DEPRECATED;
}

int default_group()
{
  return IOP_GROUP_TONE | IOP_GROUP_GRADING;
}

dt_iop_colorspace_type_t default_colorspace(dt_iop_module_t *self,
                                            dt_dev_pixelpipe_t *pipe,
                                            dt_dev_pixelpipe_iop_t *piece)
{
  return IOP_CS_LAB;
}

int legacy_params(dt_iop_module_t *self,
                  const void *const old_params,
                  const int old_version,
                  void **new_params,
                  int32_t *new_params_size,
                  int *new_version)
{
  typedef struct dt_iop_global_tonemap_params_v3_t
  {
    _iop_operator_t operator; // $DEFAULT: OPERATOR_DRAGO
    struct
    {
      float bias;
      float max_light;
    } drago;
    float detail;
  } dt_iop_global_tonemap_params_v3_t;

  if(old_version < 3)
  {
    typedef struct dt_iop_global_tonemap_params_v1_t
    {
      _iop_operator_t operator; // $DEFAULT: OPERATOR_DRAGO
      struct
      {
        float bias;
        float max_light;
      } drago;
    } dt_iop_global_tonemap_params_v1_t;

    const dt_iop_global_tonemap_params_v1_t *o = old_params;
    dt_iop_global_tonemap_params_v3_t *n =
      malloc(sizeof(dt_iop_global_tonemap_params_v3_t));

    // only appended detail, 0 is no-op
    memcpy(n, o, sizeof(dt_iop_global_tonemap_params_v1_t));
    n->detail = 0.0f;

    *new_params = n;
    *new_params_size = sizeof(dt_iop_global_tonemap_params_v3_t);
    *new_version = 3;
    return 0;
  }
  return 1;
}

int process_halide(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  const dt_iop_global_tonemap_data_t *const d = piece->data;
  if(d->detail == 0.f)
  {
    if(d->operator == OPERATOR_DRAGO)
      return call->backend->drago(call->input, d->bias_power, d->max_light, call->output);
    return call->backend->globaltonemap(call->input, d->operator == OPERATOR_FILMIC, call->output);
  }

  const float scale = fmaxf(piece->iscale / piece->processed_roi_in.scale, 1.f);
  const float sigma = .03f * fminf(piece->buf_in.width, piece->buf_in.height) / scale;
  dt_bilateral_t grid;
  dt_bilateral_grid_size(&grid, call->input->dim[0].extent, call->input->dim[1].extent, 100.f, sigma, 8.f);
  const float gain = -.04f * d->detail * grid.sigma_r;
  if(d->operator == OPERATOR_DRAGO)
    return call->backend->drago_detail(call->input, d->bias_power, d->max_light,
                                        grid.size_x, grid.size_y, grid.size_z, grid.sigma_s,
                                        grid.sigma_s_inv, grid.sigma_r_inv, gain, call->output);
  return call->backend->globaltonemap_detail(call->input, d->operator == OPERATOR_FILMIC,
                                             grid.size_x, grid.size_y, grid.size_z, grid.sigma_s,
                                             grid.sigma_s_inv, grid.sigma_r_inv, gain, call->output);
}

void commit_params(dt_iop_module_t *self, dt_iop_params_t *p1, dt_dev_pixelpipe_t *pipe,
                   dt_dev_pixelpipe_iop_t *piece)
{
  const dt_iop_global_tonemap_params_t *const p = p1;
  dt_iop_global_tonemap_data_t *const d = piece->data;
  d->operator = p->operator;
  d->bias_power = logf(fmaxf(.0001f, p->drago.bias)) / logf(.5f);
  d->max_light = p->drago.max_light;
  d->detail = p->detail;

  // both the peak and the bilateral grid depend on pixels outside the window
  piece->region = d->operator == OPERATOR_DRAGO || d->detail != 0.f
    ? DT_DEV_REGION_WHOLE : DT_DEV_REGION_POINTWISE;
}

void gui_changed(dt_iop_module_t *self, GtkWidget *w, void *previous)
{
  dt_iop_global_tonemap_gui_data_t *g = self->gui_data;
  dt_iop_global_tonemap_params_t *p = self->params;

  if(!w || w == g->operator)
  {
    gtk_widget_set_visible(g->drago.bias, p->operator == OPERATOR_DRAGO);
    gtk_widget_set_visible(g->drago.max_light, p->operator == OPERATOR_DRAGO);
  }
}

void gui_update(dt_iop_module_t *self)
{
  gui_changed(self, NULL, NULL);
}

void gui_init(dt_iop_module_t *self)
{
  dt_iop_global_tonemap_gui_data_t *g = IOP_GUI_ALLOC(global_tonemap);

  g->operator = dt_bauhaus_combobox_from_params(self, N_("operator"));
  gtk_widget_set_tooltip_text(g->operator, _("the global tonemap operator"));

  g->drago.bias = dt_bauhaus_slider_from_params(self, "drago.bias");
  gtk_widget_set_tooltip_text(g->drago.bias, _("the bias for tonemapper controls the linearity, "
                                               "the higher the more details in blacks"));

  g->drago.max_light = dt_bauhaus_slider_from_params(self, "drago.max_light");
  gtk_widget_set_tooltip_text(g->drago.max_light, _("the target light for tonemapper specified as cd/m2"));

  g->detail = dt_bauhaus_slider_from_params(self, N_("detail"));
  dt_bauhaus_slider_set_digits(g->detail, 3);
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
