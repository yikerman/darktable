/*
    This file is part of darktable,
    Copyright (C) 2009-2026 darktable developers.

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

#include "common/darktable.h"
#include "common/debug.h"
#include "common/math.h"
#include "control/control.h"
#include "develop/develop.h"
#include "develop/imageop.h"
#include "develop/tiling.h"
#include "gui/draw.h"
#include "gui/gtk.h"
#include "gui/presets.h"
#include "halide/kernels.h"
#include "iop/iop_api.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>


// #define DT_GUI_EQUALIZER_INSET 5
// #define DT_GUI_CURVE_INFL .3f

DT_MODULE_INTROSPECTION(1, dt_iop_equalizer_params_t)


#define DT_IOP_EQUALIZER_RES 64
#define DT_IOP_EQUALIZER_BANDS 6
#define DT_IOP_EQUALIZER_MAX_LEVEL 6

typedef struct dt_iop_equalizer_params_t
{
  float equalizer_x[3][DT_IOP_EQUALIZER_BANDS], equalizer_y[3][DT_IOP_EQUALIZER_BANDS];
} dt_iop_equalizer_params_t;

typedef enum dt_iop_equalizer_channel_t
{
  DT_IOP_EQUALIZER_L = 0,
  DT_IOP_EQUALIZER_a = 1,
  DT_IOP_EQUALIZER_b = 2
} dt_iop_equalizer_channel_t;

typedef struct dt_iop_equalizer_gui_data_t
{
  dt_draw_curve_t *minmax_curve; // curve for gui to draw
  GtkBox *hbox;
  GtkDrawingArea *area;
  GtkComboBox *presets;
  GtkRadioButton *channel_button[3];
  double mouse_x, mouse_y, mouse_pick;
  float mouse_radius;
  dt_iop_equalizer_params_t drag_params;
  int dragging;
  int x_move;
  dt_iop_equalizer_channel_t channel;
  float draw_xs[DT_IOP_EQUALIZER_RES], draw_ys[DT_IOP_EQUALIZER_RES];
  float draw_min_xs[DT_IOP_EQUALIZER_RES], draw_min_ys[DT_IOP_EQUALIZER_RES];
  float draw_max_xs[DT_IOP_EQUALIZER_RES], draw_max_ys[DT_IOP_EQUALIZER_RES];
  float band_hist[DT_IOP_EQUALIZER_BANDS];
  float band_max;
} dt_iop_equalizer_gui_data_t;

// zoom can create more levels than there are bands, bounded by the shorter image dimension
#define DT_IOP_EQUALIZER_DEPTH (sizeof(int) * CHAR_BIT)

typedef struct dt_iop_equalizer_data_t
{
  dt_draw_curve_t *curve[2];
  int levels;
  float gain[DT_IOP_EQUALIZER_DEPTH][2];
} dt_iop_equalizer_data_t;


const char *name()
{
  return _("legacy equalizer");
}


int default_group()
{
  return IOP_GROUP_CORRECT | IOP_GROUP_EFFECTS;
}

int flags()
{
  return IOP_FLAGS_DEPRECATED | IOP_FLAGS_ALLOW_TILING;
}

dt_iop_colorspace_type_t default_colorspace(dt_iop_module_t *self,
                                            dt_dev_pixelpipe_t *pipe,
                                            dt_dev_pixelpipe_iop_t *piece)
{
  return IOP_CS_LAB;
}

const char *deprecated_msg()
{
  return _("this module is deprecated. better use contrast equalizer module instead.");
}


static int _levels(const dt_dev_pixelpipe_iop_t *piece)
{
  const dt_iop_roi_t *const domain = &piece->plan.domain;
  const int depth = (int)g_bit_storage(MIN(domain->width, domain->height)) - 1;
  const float first = 1.f + dt_log2f(piece->iscale / domain->scale);
  return CLAMP((int)(DT_IOP_EQUALIZER_MAX_LEVEL - first + .5f), 0, depth);
}

void modify_roi_in(dt_iop_module_t *self, dt_dev_pixelpipe_iop_t *piece,
                   const dt_iop_roi_t *roi_out, dt_iop_roi_t *roi_in)
{
  // prediction and update each reach one neighbor on both passes
  const int step = 1 << _levels(piece);
  *roi_in = dt_iop_window_input(piece, roi_out, 4 * (step - 1));
  // the even samples of every level must coincide with those of the full frame
  const int dx = (roi_in->x - piece->plan.domain.x) % step;
  const int dy = (roi_in->y - piece->plan.domain.y) % step;
  roi_in->x -= dx;
  roi_in->y -= dy;
  roi_in->width += dx;
  roi_in->height += dy;
}

static void _resolve(dt_dev_pixelpipe_iop_t *piece, const dt_iop_buffer_dsc_t *input)
{
  dt_iop_equalizer_data_t *const d = piece->data;
  const dt_dev_pixelpipe_t *const pipe = piece->pipe;
  const dt_iop_roi_t *const domain = &piece->plan.domain;
  const int side = MIN(domain->width, domain->height);
  const int full = MIN(pipe->iwidth, pipe->iheight) * pipe->iscale;
  const int bands = MIN(DT_IOP_EQUALIZER_MAX_LEVEL, (int)g_bit_storage(full));
  const float first = 1.f + dt_log2f(piece->iscale / domain->scale);
  const float last = MIN(DT_IOP_EQUALIZER_MAX_LEVEL,
                         first + g_bit_storage(side * piece->iscale / domain->scale));
  d->levels = _levels(piece);
  for(int k = 0; k < d->levels; k++)
  {
    const float level = (last - first) * k / d->levels + first;
    const float band = CLAMP(1.f - level / bands, 0.f, 1.f);
    for(int ch = 0; ch < 2; ch++)
      d->gain[k][ch] = 2.f * dt_draw_curve_calc_value(d->curve[ch], band);
  }
}

void tiling_callback(dt_iop_module_t *self, dt_dev_pixelpipe_iop_t *piece,
                     const dt_iop_roi_t *roi_in, const dt_iop_roi_t *roi_out,
                     dt_develop_tiling_t *tiling)
{
  default_tiling_callback(self, piece, roi_in, roi_out, tiling);
  const dt_iop_equalizer_data_t *const d = piece->data;
  if(d->levels)
  {
    // the two pyramids round odd dimensions up. The axis pass uses three channels
    tiling->factor += 2.75f;
    tiling->factor_cl = tiling->factor;
  }
}

int process_halide(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  const dt_iop_equalizer_data_t *const d = piece->data;
  const dt_halide_backend_t *const backend = call->backend;
  if(!d->levels) return backend->copy_window(call->input, 0, 0, call->output);

  const halide_dimension_t *const in = call->input->dim;
  dt_iop_roi_t roi = { in[0].min, in[1].min, in[0].extent, in[1].extent, piece->plan.domain.scale };
  dt_halide_buffer_t *bands[DT_IOP_EQUALIZER_DEPTH] = { NULL };
  dt_halide_buffer_t *low[DT_IOP_EQUALIZER_DEPTH] = { NULL };
  int err = 0;

  // only even rows and columns feed the next level. Off this grid
  // the forward and inverse lifting steps cancel
  halide_buffer_t *current = call->input;
  for(int k = 0; k < d->levels; k++)
  {
    if(dt_dev_piece_shutdown(piece, TRUE))
    {
      err = halide_error_code_generic_error;
      goto cleanup;
    }
    bands[k] = dt_halide_alloc(backend, &roi);
    if(k) low[k] = dt_halide_alloc(backend, &roi);
    if(!bands[k] || (k && !low[k]))
    {
      err = halide_error_code_out_of_memory;
      goto cleanup;
    }
    err = backend->equalizer_decompose(current, k ? 2 : 1, in[0].extent >> k, in[1].extent >> k,
                                       d->gain[k][0], d->gain[k][1], &bands[k]->buffer);
    if(err) goto cleanup;
    current = &bands[k]->buffer;
    roi.width = (roi.width + 1) / 2;
    roi.height = (roi.height + 1) / 2;
  }

  for(int k = d->levels - 1; k >= 0; k--)
  {
    halide_buffer_t *const output = k ? &low[k]->buffer : call->output;
    err = backend->equalizer_reconstruct(&bands[k]->buffer, current, call->input,
                                         k == d->levels - 1, output);
    if(err) break;
    current = output;
  }

cleanup:
  for(int k = 0; k < d->levels; k++)
  {
    dt_halide_free(bands[k]);
    dt_halide_free(low[k]);
  }
  return err;
}

void commit_params(dt_iop_module_t *self, dt_iop_params_t *p1, dt_dev_pixelpipe_t *pipe,
                   dt_dev_pixelpipe_iop_t *piece)
{
  dt_iop_equalizer_data_t *const d = piece->data;
  const dt_iop_equalizer_params_t *const p = p1;
  piece->region = DT_DEV_REGION_WINDOW;
  for(int ch = 0; ch < 2; ch++)
    for(int k = 0; k < DT_IOP_EQUALIZER_BANDS; k++)
      dt_draw_curve_set_point(d->curve[ch], k, p->equalizer_x[ch][k], p->equalizer_y[ch][k]);
}

void init_pipe(dt_iop_module_t *self, dt_dev_pixelpipe_t *pipe, dt_dev_pixelpipe_iop_t *piece)
{
  dt_iop_equalizer_data_t *const d = calloc(1, sizeof(*d));
  const dt_iop_equalizer_params_t *const default_params = self->default_params;
  piece->data = d;
  piece->resolve = _resolve;
  piece->resolved = &piece->plan.domain;
  piece->resolved_size = sizeof(piece->plan.domain);
  // the original transform uses the second curve for both chroma channels
  for(int ch = 0; ch < 2; ch++)
  {
    d->curve[ch] = dt_draw_curve_new(0.0, 1.0, CATMULL_ROM);
    for(int k = 0; k < DT_IOP_EQUALIZER_BANDS; k++)
      dt_draw_curve_add_point(d->curve[ch], default_params->equalizer_x[ch][k],
                              default_params->equalizer_y[ch][k]);
  }
}

void cleanup_pipe(dt_iop_module_t *self, dt_dev_pixelpipe_t *pipe, dt_dev_pixelpipe_iop_t *piece)
{
  dt_iop_equalizer_data_t *const d = piece->data;
  for(int ch = 0; ch < 2; ch++) dt_draw_curve_destroy(d->curve[ch]);
  free(piece->data);
  piece->data = NULL;
}

void gui_update(dt_iop_module_t *self)
{
  // nothing to do, gui curve is read directly from params during expose event.
  // gtk_widget_queue_draw(self->widget);
}

void init(dt_iop_module_t *self)
{
  self->params = calloc(1, sizeof(dt_iop_equalizer_params_t));
  self->default_params = calloc(1, sizeof(dt_iop_equalizer_params_t));
  self->default_enabled = FALSE; // we're a rather slow and rare op.
  self->params_size = sizeof(dt_iop_equalizer_params_t);
  self->gui_data = NULL;
  dt_iop_equalizer_params_t *d = self->default_params;
  for(int ch = 0; ch < 3; ch++)
  {
    for(int k = 0; k < DT_IOP_EQUALIZER_BANDS; k++)
      d->equalizer_x[ch][k] = k / (float)(DT_IOP_EQUALIZER_BANDS - 1);
    for(int k = 0; k < DT_IOP_EQUALIZER_BANDS; k++) d->equalizer_y[ch][k] = 0.5f;
  }
}

void gui_init(dt_iop_module_t *self)
{
  IOP_GUI_ALLOC(equalizer);

  self->widget = dt_ui_label_new(_("this module will be removed in the future\nand is only here so you can "
                                   "switch it off\nand move to the new equalizer."));
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
