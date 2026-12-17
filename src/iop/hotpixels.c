/*
    This file is part of darktable,
    Copyright (C) 2011-2026 darktable developers.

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
#include "control/control.h"
#include "develop/imageop.h"
#include "develop/imageop_gui.h"
#include "develop/tiling.h"
#include "gui/accelerators.h"
#include "gui/gtk.h"
#include "halide/kernels.h"
#include "iop/iop_api.h"

#include <gtk/gtk.h>
#include <stdlib.h>

DT_MODULE_INTROSPECTION(1, dt_iop_hotpixels_params_t)

typedef struct dt_iop_hotpixels_params_t
{
  float strength;  // $MIN: 0.0 $MAX: 1.0 $DEFAULT: 0.25
  float threshold; // $MIN: 0.0 $MAX: 1.0 $DEFAULT: 0.05
  gboolean markfixed;  // $DEFAULT: FALSE $DESCRIPTION: "mark fixed pixels"
  gboolean permissive; // $DEFAULT: FALSE $DESCRIPTION: "detect by 3 neighbors"
} dt_iop_hotpixels_params_t;

typedef struct dt_iop_hotpixels_gui_data_t
{
  GtkWidget *threshold, *strength;
  GtkWidget *markfixed;
  GtkWidget *permissive;
  GtkLabel *message;
} dt_iop_hotpixels_gui_data_t;

typedef struct dt_iop_hotpixels_data_t
{
  float threshold;
  float multiplier;
  int required;
  gboolean markfixed;
  gboolean monochrome;
  uint32_t filters, xtrans[3];
} dt_iop_hotpixels_data_t;

const char *name()
{
  return _("hot pixels");
}

const char **description(dt_iop_module_t *self)
{
  return dt_iop_set_description(self, _("remove abnormally bright pixels\n"
                                        "by dampening them with neighbors"),
                                      _("corrective"),
                                      _("linear, raw, scene-referred"),
                                      _("reconstruction, raw"),
                                      _("linear, raw, scene-referred"));
}


int default_group()
{
  return IOP_GROUP_CORRECT | IOP_GROUP_TECHNICAL;
}

int flags()
{
  return IOP_FLAGS_SUPPORTS_BLENDING | IOP_FLAGS_ONE_INSTANCE | IOP_FLAGS_ALLOW_TILING;
}

dt_iop_colorspace_type_t default_colorspace(dt_iop_module_t *self,
                                            dt_dev_pixelpipe_t *pipe,
                                            dt_dev_pixelpipe_iop_t *piece)
{
  return IOP_CS_RAW;
}

void modify_roi_in(dt_iop_module_t *self, dt_dev_pixelpipe_iop_t *piece,
                   const dt_iop_roi_t *roi_out, dt_iop_roi_t *roi_in)
{
  const dt_iop_hotpixels_data_t *const d = piece->data;
  dt_iop_roi_t sites = *roi_out;
  if(d->markfixed)
  {
    sites.x -= 10;
    sites.width += 20;
  }
  *roi_in = dt_iop_window_input(piece, &sites, d->monochrome ? 1 : 2);
}

void tiling_callback(dt_iop_module_t *self, dt_dev_pixelpipe_iop_t *piece,
                     const dt_iop_roi_t *roi_in, const dt_iop_roi_t *roi_out,
                     dt_develop_tiling_t *tiling)
{
  default_tiling_callback(self, piece, roi_in, roi_out, tiling);
  const dt_iop_hotpixels_data_t *const d = piece->data;
  if(d->markfixed)
  {
    const float plane = (float)(roi_out->width + 20) * roi_out->height
                        / ((float)roi_in->width * roi_in->height * piece->dsc_in.channels);
    tiling->factor += plane;
    tiling->maxbuf = MAX(tiling->maxbuf, plane);
    tiling->factor_cl = tiling->factor;
    tiling->maxbuf_cl = tiling->maxbuf;
  }
}

static void _resolve(dt_dev_pixelpipe_iop_t *piece, const dt_iop_buffer_dsc_t *input)
{
  dt_iop_hotpixels_data_t *const d = piece->data;
  d->filters = d->monochrome ? 0 : input->filters;
  if(d->filters == 9) dt_halide_pack_xtrans(d->xtrans, input->xtrans);
}

#define DETECTOR_ARGS(d) (d)->filters, (d)->xtrans[0], (d)->xtrans[1], (d)->xtrans[2], \
                         (d)->threshold, (d)->multiplier, (d)->required

int process_halide(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  const dt_iop_hotpixels_data_t *const d = piece->data;
  const __typeof__(call->backend->hotpixels) correct =
    d->markfixed ? call->backend->hotpixels_mark : call->backend->hotpixels;
  return correct(call->input, DETECTOR_ARGS(d), call->output);
}

static int _record_count(dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  const dt_iop_hotpixels_data_t *const d = piece->data;
  uint32_t count;
  halide_buffer_t result = { .host = (uint8_t *)&count, .type = { .code = halide_type_uint, .bits = 32 } };
  int err = call->backend->hotpixels_count(call->input, DETECTOR_ARGS(d), call->output, &result);
  if(!err) err = halide_copy_to_host(NULL, &result);
  halide_device_free(NULL, &result);
  if(!err) dt_dev_pixelpipe_record_result(piece, &count, sizeof(count));
  return err;
}

#undef DETECTOR_ARGS

void reload_defaults(dt_iop_module_t *self)
{
  const dt_image_t *img = &self->dev->image_storage;

  const gboolean monoraw = (img->flags & DT_IMAGE_S_RAW) && (img->flags & DT_IMAGE_MONOCHROME);
  const gboolean supported = dt_image_is_raw(img) || monoraw;
  // can't be switched on for non-raw images:
  self->hide_enable_button = !supported;
}

void commit_params(dt_iop_module_t *self, dt_iop_params_t *params, dt_dev_pixelpipe_t *pipe,
                   dt_dev_pixelpipe_iop_t *piece)
{
  const dt_iop_hotpixels_params_t *const p = (const dt_iop_hotpixels_params_t *)params;
  dt_iop_hotpixels_data_t *d = piece->data;
  d->multiplier = p->strength / 2.0;
  d->threshold = p->threshold;
  d->required = p->permissive ? 3 : 4;
  d->markfixed = p->markfixed && (!(dt_pipe_is_thumb(pipe) || dt_pipe_is_export(pipe)));

  const dt_image_t *img = &pipe->image;
  const gboolean monoraw = (img->flags & DT_IMAGE_S_RAW) && (img->flags & DT_IMAGE_MONOCHROME);
  const gboolean supported = dt_image_is_raw(img) || monoraw;
  d->monochrome = monoraw || (img->flags & DT_IMAGE_MONOCHROME_BAYER);
  if(!supported || p->strength == 0.0) piece->enabled = FALSE;
}

void init_pipe(dt_iop_module_t *self, dt_dev_pixelpipe_t *pipe, dt_dev_pixelpipe_iop_t *piece)
{
  dt_iop_hotpixels_data_t *const d = calloc(1, sizeof(*d));
  piece->data = d;
  piece->region = DT_DEV_REGION_WINDOW;
  piece->resolve = _resolve;
  piece->resolved = d;
  piece->resolved_size = sizeof(*d);
  piece->readout_source = DT_DEV_READOUT_FULL;
  piece->record_readout = _record_count;
}

void gui_update(dt_iop_module_t *self)
{
  dt_iop_hotpixels_gui_data_t *g = self->gui_data;
  dt_iop_hotpixels_params_t *p = self->params;
  dt_bauhaus_toggle_set(g->markfixed, p->markfixed);
  dt_bauhaus_toggle_set(g->permissive, p->permissive);
  gtk_label_set_text(g->message, "");

  const dt_image_t *img = &self->dev->image_storage;
  const gboolean monoraw = (img->flags & DT_IMAGE_S_RAW) && (img->flags & DT_IMAGE_MONOCHROME);
  const gboolean supported = dt_image_is_raw(img) || monoraw;
  // can't be switched on for non-raw images:
  self->hide_enable_button = !supported;

  gtk_stack_set_visible_child_name(GTK_STACK(self->widget), self->hide_enable_button ? "non_raw" : "raw");
}

static void _ui_pipe_done(gpointer instance, dt_iop_module_t *self)
{
  dt_iop_hotpixels_gui_data_t *const g = self->gui_data;
  uint32_t count;
  char *const str = dt_dev_pixelpipe_read_result(self, &count, sizeof(count))
    ? g_strdup_printf(ngettext("fixed %d pixel", "fixed %d pixels", count), (int)count)
    : NULL;
  gtk_label_set_text(g->message, str ? str : "");
  g_free(str);
}

void gui_init(dt_iop_module_t *self)
{
  dt_iop_hotpixels_gui_data_t *g = IOP_GUI_ALLOC(hotpixels);

  GtkWidget *box_raw = self->widget = dt_gui_vbox();

  g->threshold = dt_bauhaus_slider_from_params(self, N_("threshold"));
  dt_bauhaus_slider_set_digits(g->threshold, 4);
  gtk_widget_set_tooltip_text(g->threshold, _("lower threshold for hot pixel"));

  g->strength = dt_bauhaus_slider_from_params(self, N_("strength"));
  dt_bauhaus_slider_set_digits(g->strength, 4);
  gtk_widget_set_tooltip_text(g->strength, _("strength of hot pixel correction"));

  // 3 neighbours
  g->permissive = dt_bauhaus_toggle_from_params(self, "permissive");

  // mark fixed pixels
  GtkWidget *hbox = self->widget = dt_gui_hbox();
  g->markfixed = dt_bauhaus_toggle_from_params(self, "markfixed");
  g->message = GTK_LABEL(dt_ui_label_new(""));
  dt_gui_box_add(hbox, g->message);
  dt_gui_box_add(box_raw, hbox);

  // start building top level widget
  self->widget = gtk_stack_new();
  gtk_stack_set_homogeneous(GTK_STACK(self->widget), FALSE);

  GtkWidget *label_non_raw = dt_ui_label_new(_("hot pixel correction\nonly works for raw images."));

  gtk_stack_add_named(GTK_STACK(self->widget), label_non_raw, "non_raw");
  gtk_stack_add_named(GTK_STACK(self->widget), box_raw, "raw");
  DT_CONTROL_SIGNAL_HANDLE(DT_SIGNAL_DEVELOP_UI_PIPE_FINISHED, _ui_pipe_done);
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

