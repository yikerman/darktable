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
#include "common/gaussian.h"
#include "common/math.h"
#include "develop/imageop.h"
#include "develop/imageop_gui.h"
#include "gui/gtk.h"
#include "halide/filters.h"
#include "iop/iop_api.h"

#include <math.h>
#include <stdlib.h>

#define UNBOUND_L 1
#define UNBOUND_A 2
#define UNBOUND_B 4
#define UNBOUND_SHADOWS_L UNBOUND_L
#define UNBOUND_SHADOWS_A UNBOUND_A
#define UNBOUND_SHADOWS_B UNBOUND_B
#define UNBOUND_HIGHLIGHTS_L (UNBOUND_L << 3) /* 8 */
#define UNBOUND_HIGHLIGHTS_A (UNBOUND_A << 3) /* 16 */
#define UNBOUND_HIGHLIGHTS_B (UNBOUND_B << 3) /* 32 */
#define UNBOUND_GAUSSIAN 64
#define UNBOUND_BILATERAL 128
#define UNBOUND_DEFAULT                                                                                      \
  (UNBOUND_SHADOWS_L | UNBOUND_SHADOWS_A | UNBOUND_SHADOWS_B | UNBOUND_HIGHLIGHTS_L | UNBOUND_HIGHLIGHTS_A   \
   | UNBOUND_HIGHLIGHTS_B | UNBOUND_GAUSSIAN)

DT_MODULE_INTROSPECTION(5, dt_iop_shadhi_params_t)

typedef enum dt_iop_shadhi_algo_t
{
  SHADHI_ALGO_GAUSSIAN, // $DESCRIPTION: "gaussian"
  SHADHI_ALGO_BILATERAL // $DESCRIPTION: "bilateral filter"
} dt_iop_shadhi_algo_t;

typedef struct dt_iop_shadhi_params_t
{
  dt_gaussian_order_t order; // $DEFAULT: DT_IOP_GAUSSIAN_ZERO
  float radius;     // $MIN: 0.1 $MAX: 500.0 $DEFAULT: 100.0
  float shadows;    // $MIN: -100.0 $MAX: 100.0 $DEFAULT: 50.0
  float whitepoint; // $MIN: -10.0 $MAX: 10.0 $DEFAULT: 0.0 $DESCRIPTION: "white point adjustment"
  float highlights; // $MIN: -100.0 $MAX: 100.0 $DEFAULT: -50.0
  float reserved2;
  float compress;   // $MIN: 0.0 $MAX: 100.0 $DEFAULT: 50.0
  float shadows_ccorrect;    // $MIN: 0.0 $MAX: 100.0 $DEFAULT: 100.0 $DESCRIPTION: "shadows color adjustment"
  float highlights_ccorrect; // $MIN: 0.0 $MAX: 100.0 $DEFAULT: 50.0 $DESCRIPTION: "highlights color adjustment"
  unsigned int flags;        // $DEFAULT: UNBOUND_DEFAULT
  float low_approximation;   // $DEFAULT: 0.000001
  dt_iop_shadhi_algo_t shadhi_algo; // $DEFAULT: SHADHI_ALGO_BILATERAL $DESCRIPTION: "soften with"
} dt_iop_shadhi_params_t;

typedef struct dt_iop_shadhi_gui_data_t
{
  GtkWidget *shadows;
  GtkWidget *highlights;
  GtkWidget *whitepoint;
  GtkWidget *radius;
  GtkWidget *compress;
  GtkWidget *shadows_ccorrect;
  GtkWidget *highlights_ccorrect;
  GtkWidget *shadhi_algo;
} dt_iop_shadhi_gui_data_t;

typedef struct dt_iop_shadhi_data_t
{
  dt_gaussian_order_t order;
  float radius;
  float shadows;
  float highlights;
  float whitepoint;
  float compress;
  float shadows_ccorrect;
  float highlights_ccorrect;
  unsigned int flags;
  float low_approximation;
  dt_iop_shadhi_algo_t shadhi_algo;
  gboolean unbound_mask;
} dt_iop_shadhi_data_t;

const char *name()
{
  return _("shadows and highlights");
}

int flags()
{
  return IOP_FLAGS_INCLUDE_IN_STYLES | IOP_FLAGS_SUPPORTS_BLENDING;
}

int default_group()
{
  return IOP_GROUP_BASIC | IOP_GROUP_GRADING;
}

dt_iop_colorspace_type_t default_colorspace(dt_iop_module_t *self,
                                            dt_dev_pixelpipe_t *pipe,
                                            dt_dev_pixelpipe_iop_t *piece)
{
  return IOP_CS_LAB;
}

const char **description(dt_iop_module_t *self)
{
  return dt_iop_set_description(self, _("modify the tonal range of the shadows and highlights\n"
                                        "of an image by enhancing local contrast"),
                                      _("corrective and creative"),
                                      _("linear or non-linear, Lab, display-referred"),
                                      _("non-linear, Lab"),
                                      _("non-linear, Lab, display-referred"));
}

int legacy_params(dt_iop_module_t *self,
                  const void *const old_params,
                  const int old_version,
                  void **new_params,
                  int32_t *new_params_size,
                  int *new_version)
{
  typedef struct dt_iop_shadhi_params_v5_t
  {
    dt_gaussian_order_t order;
    float radius;
    float shadows;
    float whitepoint;
    float highlights;
    float reserved2;
    float compress;
    float shadows_ccorrect;
    float highlights_ccorrect;
    unsigned int flags;
    float low_approximation;
    dt_iop_shadhi_algo_t shadhi_algo;
  } dt_iop_shadhi_params_v5_t;

  if(old_version == 1)
  {
    typedef struct dt_iop_shadhi_params_v1_t
    {
      dt_gaussian_order_t order;
      float radius;
      float shadows;
      float reserved1;
      float highlights;
      float reserved2;
      float compress;
    } dt_iop_shadhi_params_v1_t;

    const dt_iop_shadhi_params_v1_t *old = old_params;
    dt_iop_shadhi_params_v5_t *new = malloc(sizeof(dt_iop_shadhi_params_v5_t));
    new->order = old->order;
    new->radius = fabs(old->radius);
    new->shadows = 0.5f * old->shadows;
    new->whitepoint = old->reserved1;
    new->reserved2 = old->reserved2;
    new->highlights = -0.5f * old->highlights;
    new->flags = 0;
    new->compress = old->compress;
    new->shadows_ccorrect = 100.0f;
    new->highlights_ccorrect = 0.0f;
    new->low_approximation = 0.01f;
    new->shadhi_algo = old->radius < 0.0f ? SHADHI_ALGO_BILATERAL : SHADHI_ALGO_GAUSSIAN;

    *new_params = new;
    *new_params_size = sizeof(dt_iop_shadhi_params_v5_t);
    *new_version = 5;
    return 0;
  }
  else if(old_version == 2)
  {
    typedef struct dt_iop_shadhi_params_v2_t
    {
      dt_gaussian_order_t order;
      float radius;
      float shadows;
      float reserved1;
      float highlights;
      float reserved2;
      float compress;
      float shadows_ccorrect;
      float highlights_ccorrect;
    } dt_iop_shadhi_params_v2_t;

    const dt_iop_shadhi_params_v2_t *old = old_params;
    dt_iop_shadhi_params_v5_t *new = malloc(sizeof(dt_iop_shadhi_params_v5_t));
    new->order = old->order;
    new->radius = fabs(old->radius);
    new->shadows = old->shadows;
    new->whitepoint = old->reserved1;
    new->reserved2 = old->reserved2;
    new->highlights = old->highlights;
    new->compress = old->compress;
    new->shadows_ccorrect = old->shadows_ccorrect;
    new->highlights_ccorrect = old->highlights_ccorrect;
    new->flags = 0;
    new->low_approximation = 0.01f;
    new->shadhi_algo = old->radius < 0.0f ? SHADHI_ALGO_BILATERAL : SHADHI_ALGO_GAUSSIAN;

    *new_params = new;
    *new_params_size = sizeof(dt_iop_shadhi_params_v5_t);
    *new_version = 5;
    return 0;
  }
  else if(old_version == 3)
  {
    typedef struct dt_iop_shadhi_params_v3_t
    {
      dt_gaussian_order_t order;
      float radius;
      float shadows;
      float reserved1;
      float highlights;
      float reserved2;
      float compress;
      float shadows_ccorrect;
      float highlights_ccorrect;
      unsigned int flags;
    } dt_iop_shadhi_params_v3_t;

    const dt_iop_shadhi_params_v3_t *old = old_params;
    dt_iop_shadhi_params_v5_t *new = malloc(sizeof(dt_iop_shadhi_params_v5_t));
    new->order = old->order;
    new->radius = fabs(old->radius);
    new->shadows = old->shadows;
    new->whitepoint = old->reserved1;
    new->reserved2 = old->reserved2;
    new->highlights = old->highlights;
    new->compress = old->compress;
    new->shadows_ccorrect = old->shadows_ccorrect;
    new->highlights_ccorrect = old->highlights_ccorrect;
    new->flags = old->flags;
    new->low_approximation = 0.01f;
    new->shadhi_algo = old->radius < 0.0f ? SHADHI_ALGO_BILATERAL : SHADHI_ALGO_GAUSSIAN;

    *new_params = new;
    *new_params_size = sizeof(dt_iop_shadhi_params_v5_t);
    *new_version = 5;
    return 0;
  }
  else if(old_version == 4)
  {
    typedef struct dt_iop_shadhi_params_v4_t
    {
      dt_gaussian_order_t order;
      float radius;
      float shadows;
      float whitepoint;
      float highlights;
      float reserved2;
      float compress;
      float shadows_ccorrect;
      float highlights_ccorrect;
      unsigned int flags;
      float low_approximation;
    } dt_iop_shadhi_params_v4_t;

    const dt_iop_shadhi_params_v4_t *old = old_params;
    dt_iop_shadhi_params_v5_t *new = malloc(sizeof(dt_iop_shadhi_params_v5_t));
    new->order = old->order;
    new->radius = fabs(old->radius);
    new->shadows = old->shadows;
    new->whitepoint = old->whitepoint;
    new->reserved2 = old->reserved2;
    new->highlights = old->highlights;
    new->compress = old->compress;
    new->shadows_ccorrect = old->shadows_ccorrect;
    new->highlights_ccorrect = old->highlights_ccorrect;
    new->flags = old->flags;
    new->low_approximation = old->low_approximation;
    new->shadhi_algo = old->radius < 0.0f ? SHADHI_ALGO_BILATERAL : SHADHI_ALGO_GAUSSIAN;

    *new_params = new;
    *new_params_size = sizeof(dt_iop_shadhi_params_v5_t);
    *new_version = 5;
    return 0;
  }
  return 1;
}

static float _color_weight(const float adjustment, const float strength)
{
  const float weight = CLIP(adjustment / 100.f);
  return strength < 0.f ? 1.f - weight : weight;
}

void commit_params(dt_iop_module_t *self, dt_iop_params_t *p1, dt_dev_pixelpipe_t *pipe,
                   dt_dev_pixelpipe_iop_t *piece)
{
  const dt_iop_shadhi_params_t *const p = p1;
  dt_iop_shadhi_data_t *const d = piece->data;

  // the bilateral grid spacing and the Gaussian scan endpoints depend on the full frame
  piece->region = DT_DEV_REGION_WHOLE;
  d->order = p->order;
  d->radius = fmaxf(.1f, p->radius);
  d->shadows = 2.f * CLAMPF(p->shadows / 100.f, -1.f, 1.f);
  d->highlights = 2.f * CLAMPF(p->highlights / 100.f, -1.f, 1.f);
  d->whitepoint = fmaxf(1.f - p->whitepoint / 100.f, .01f);
  d->compress = CLAMPF(p->compress / 100.f, 0.f, .99f);
  d->shadows_ccorrect = _color_weight(p->shadows_ccorrect, d->shadows);
  d->highlights_ccorrect = _color_weight(p->highlights_ccorrect, d->highlights);
  d->flags = p->flags;
  d->low_approximation = p->low_approximation;
  d->shadhi_algo = p->shadhi_algo;
  const unsigned int mask = p->shadhi_algo == SHADHI_ALGO_GAUSSIAN ? UNBOUND_GAUSSIAN : UNBOUND_BILATERAL;
  d->unbound_mask = (p->flags & mask) != 0;
}

int process_halide(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  const dt_iop_shadhi_data_t *const d = piece->data;
  const dt_halide_backend_t *const backend = call->backend;
  const halide_dimension_t *const in = call->input->dim, *const out = call->output->dim;
  const dt_iop_roi_t roi = { out[0].min, out[1].min, out[0].extent, out[1].extent,
                             piece->processed_roi_in.scale };
  const float sigma = d->radius * roi.scale / piece->iscale;
  dt_halide_buffer_t *const base = dt_halide_alloc(backend, &roi);
  if(!base) return halide_error_code_out_of_memory;

  int err;
  if(d->shadhi_algo == SHADHI_ALGO_GAUSSIAN)
  {
    const dt_halide_gaussian_t g = dt_halide_gaussian(sigma, d->order);
    err = backend->gaussian_lab(call->input, DT_HALIDE_GAUSSIAN(g), d->unbound_mask, &base->buffer);
  }
  else
  {
    dt_bilateral_t grid;
    dt_bilateral_grid_size(&grid, in[0].extent, in[1].extent, 100.f, sigma, 100.f);
    err = backend->bilateral_grid(call->input, grid.size_x, grid.size_y, grid.size_z, grid.sigma_s,
                                  grid.sigma_s_inv, grid.sigma_r_inv, .04f * grid.sigma_r, FALSE,
                                  &base->buffer);
  }
  if(!err)
    err = backend->shadhi(call->input, &base->buffer, d->highlights, d->shadows, d->whitepoint,
                          d->compress, d->highlights_ccorrect, d->shadows_ccorrect, d->flags,
                          d->unbound_mask, d->low_approximation, call->output);
  dt_halide_free(base);
  return err;
}

void init_pipe(dt_iop_module_t *self, dt_dev_pixelpipe_t *pipe, dt_dev_pixelpipe_iop_t *piece)
{
  piece->data = calloc(1, sizeof(dt_iop_shadhi_data_t));
}

void cleanup_pipe(dt_iop_module_t *self, dt_dev_pixelpipe_t *pipe, dt_dev_pixelpipe_iop_t *piece)
{
  free(piece->data);
  piece->data = NULL;
}

void gui_init(dt_iop_module_t *self)
{
  dt_iop_shadhi_gui_data_t *g = IOP_GUI_ALLOC(shadhi);

  g->shadows = dt_bauhaus_slider_from_params(self, N_("shadows"));
  g->highlights = dt_bauhaus_slider_from_params(self, N_("highlights"));
  g->whitepoint = dt_bauhaus_slider_from_params(self, "whitepoint");
  g->shadhi_algo = dt_bauhaus_combobox_from_params(self, "shadhi_algo");
  g->radius = dt_bauhaus_slider_from_params(self, N_("radius"));
  g->compress = dt_bauhaus_slider_from_params(self, N_("compress"));
  dt_bauhaus_slider_set_format(g->compress, "%");
  g->shadows_ccorrect = dt_bauhaus_slider_from_params(self, "shadows_ccorrect");
  dt_bauhaus_slider_set_format(g->shadows_ccorrect, "%");
  g->highlights_ccorrect = dt_bauhaus_slider_from_params(self, "highlights_ccorrect");
  dt_bauhaus_slider_set_format(g->highlights_ccorrect, "%");

  gtk_widget_set_tooltip_text(g->shadows, _("correct shadows"));
  gtk_widget_set_tooltip_text(g->highlights, _("correct highlights"));
  gtk_widget_set_tooltip_text(g->whitepoint, _("shift white point"));
  gtk_widget_set_tooltip_text(g->radius, _("spatial extent"));
  gtk_widget_set_tooltip_text(g->shadhi_algo, _("filter to use for softening. bilateral avoids halos"));
  gtk_widget_set_tooltip_text(g->compress, _("compress the effect on shadows/highlights and\npreserve mid-tones"));
  gtk_widget_set_tooltip_text(g->shadows_ccorrect, _("adjust saturation of shadows"));
  gtk_widget_set_tooltip_text(g->highlights_ccorrect, _("adjust saturation of highlights"));
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
