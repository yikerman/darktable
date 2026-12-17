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
#include "common/math.h"
#include "control/control.h"
#include "develop/develop.h"
#include "develop/imageop.h"
#include "develop/imageop_gui.h"
#include "dtgtk/gradientslider.h"
#include "gui/accelerators.h"
#include "gui/gtk.h"
#include "gui/presets.h"
#include "halide/kernels.h"
#include "imageio/imageio_common.h"
#include "iop/iop_api.h"
#include <stdlib.h>
#include <string.h>

#include <gtk/gtk.h>
#include <inttypes.h>

DT_MODULE_INTROSPECTION(2, dt_iop_dither_params_t)

typedef enum dt_iop_dither_type_t
{
  DITHER_RANDOM = 0,      // $DESCRIPTION: "random"
  DITHER_FS1BIT = 1,      // $DESCRIPTION: "Floyd-Steinberg 1-bit B&W"
  DITHER_FS1BIT_COLOR = 6,// $DESCRIPTION: "Floyd-Steinberg 1-bit RGB"
  DITHER_FS2BIT_GRAY = 7, // $DESCRIPTION: "Floyd-Steinberg 2-bit gray"
  DITHER_FS2BIT = 8,      // $DESCRIPTION: "Floyd-Steinberg 2-bit RGB"
  DITHER_FS4BIT_GRAY = 2, // $DESCRIPTION: "Floyd-Steinberg 4-bit gray"
  DITHER_FS4BIT = 9,      // $DESCRIPTION: "Floyd-Steinberg 4-bit RGB"
  DITHER_FS6BIT_GRAY = 10, // $DESCRIPTION: "Floyd-Steinberg 6-bit gray"
  DITHER_FS8BIT = 3,      // $DESCRIPTION: "Floyd-Steinberg 8-bit RGB"
  DITHER_FS16BIT = 4,     // $DESCRIPTION: "Floyd-Steinberg 16-bit RGB"
  DITHER_FSAUTO = 5,      // $DESCRIPTION: "Floyd-Steinberg auto"
  POSTER_2 = 0x101,	  // $DESCRIPTION: "posterize 2 levels per channel"
  POSTER_3 = 0x102,	  // $DESCRIPTION: "posterize 3 levels per channel"
  POSTER_4 = 0x103,	  // $DESCRIPTION: "posterize 4 levels per channel"
  POSTER_5 = 0x104,	  // $DESCRIPTION: "posterize 5 levels per channel"
  POSTER_6 = 0x105,	  // $DESCRIPTION: "posterize 6 levels per channel"
  POSTER_7 = 0x106,	  // $DESCRIPTION: "posterize 7 levels per channel"
  POSTER_8 = 0x107,	  // $DESCRIPTION: "posterize 8 levels per channel"
} dt_iop_dither_type_t;

#define POSTERIZE_FLAG 0x100

typedef struct dt_iop_dither_params_t
{
  dt_iop_dither_type_t dither_type; // $DEFAULT: DITHER_FSAUTO $DESCRIPTION: "method"
  int palette; // reserved for future extensions
  struct
  {
    float radius;   // reserved for future extensions
    float range[4]; // reserved for future extensions {0,0,1,1}
    float damping;  // $MIN: -200.0 $MAX: 0.0 $DEFAULT: -100.0 $DESCRIPTION: "damping"
  } random;
} dt_iop_dither_params_t;

typedef struct dt_iop_dither_gui_data_t
{
  GtkWidget *dither_type;
  GtkWidget *radius;
  GtkWidget *range;
  GtkWidget *range_label;
  GtkWidget *damping;
} dt_iop_dither_gui_data_t;

typedef struct dt_iop_dither_data_t
{
  dt_iop_dither_type_t dither_type;
  float amplitude;
  struct
  {
    int left, top, width;
    int graymode, paired_rows;
    float steps;
  } resolved;
} dt_iop_dither_data_t;

const char *name()
{
  return _("dither or posterize");
}

const char *aliases()
{
  return _("dithering|posterization|reduce bit depth");
}

const char **description(dt_iop_module_t *self)
{
  return dt_iop_set_description(self, _("reduce banding and posterization effects in output\n"
                                        "JPEGs by adding random noise, or reduce bit depth"),
                                      _("corrective, artistic"),
                                      _("non-linear, RGB, display-referred"),
                                      _("non-linear, RGB"),
                                      _("non-linear, RGB, display-referred"));
}

int default_group()
{
  return IOP_GROUP_CORRECT | IOP_GROUP_TECHNICAL;
}

int flags()
{
  return IOP_FLAGS_SUPPORTS_BLENDING;
}

dt_iop_colorspace_type_t default_colorspace(dt_iop_module_t *self,
                                            dt_dev_pixelpipe_t *pipe,
                                            dt_dev_pixelpipe_iop_t *piece)
{
  return IOP_CS_RGB;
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
    typedef struct dt_iop_dither_params_v1_t
    {
      dt_iop_dither_type_t dither_type;
      int palette;
      struct { float radius; float range[4]; float damping; } random;
    } dt_iop_dither_params_v1_t;

    const dt_iop_dither_params_v1_t *o = (dt_iop_dither_params_v1_t *)old_params;
    dt_iop_dither_params_v1_t *n = malloc(sizeof(dt_iop_dither_params_v1_t));
    memcpy(n, o, sizeof(dt_iop_dither_params_v1_t));

    *new_params = n;
    *new_params_size = sizeof(dt_iop_dither_params_v1_t);
    *new_version = 2;
    return 0;
  }
  return 1;
}

void init_presets(dt_iop_module_so_t *self)
{
  dt_database_start_transaction(darktable.db);

  dt_iop_dither_params_t tmp
      = (dt_iop_dither_params_t){ DITHER_FSAUTO, 0, { 0.0f, { 0.0f, 0.0f, 1.0f, 1.0f }, -200.0f } };
  // add the preset.
  dt_gui_presets_add_generic(_("dither"), self->op,
                             self->version(), &tmp, sizeof(dt_iop_dither_params_t), TRUE,
                             DEVELOP_BLEND_CS_NONE);
  // make it auto-apply for all images:
  // dt_gui_presets_update_autoapply(BUILTIN_PRESET("dither"), self->op, self->version(), 1);

  dt_database_release_transaction(darktable.db);
}

static int _get_dither_parameters(
        const dt_iop_dither_data_t *const data,
        const dt_dev_pixelpipe_iop_t *const piece,
        const float scale,
        unsigned int *const restrict levels)
{
  int graymode = -1;
  *levels = 65536;
  const int l1 = floorf(1.0f + dt_log2f(1.0f / scale));
  const int bds = dt_pipe_is_export(piece->pipe) ? 1 : l1 * l1;
  switch(data->dither_type)
  {
    case DITHER_FS1BIT:
      graymode = 1;
      *levels = MAX(2, MIN(bds + 1, 256));
      break;
    case DITHER_FS1BIT_COLOR:
      graymode = 0;
      *levels = MAX(2, MIN(bds + 1, 4));
      break;
    case DITHER_FS2BIT_GRAY:
      graymode = 1;
      *levels = 4;
      break;
    case DITHER_FS2BIT:
      graymode = 0;
      *levels = 4;
      break;
    case DITHER_FS4BIT_GRAY:
      graymode = 1;
      *levels = MAX(16, MIN(15 * bds + 1, 256));
      break;
    case DITHER_FS4BIT:
      graymode = 0;
      *levels = 16;
      break;
    case DITHER_FS6BIT_GRAY:
      graymode = 1;
      *levels = MAX(64, MIN(63 * bds + 1, 256));
      break;
    case DITHER_FS8BIT:
      graymode = 0;
      *levels = 256;
      break;
    case DITHER_FS16BIT:
      graymode = 0;
      *levels = 65536;
      break;
    case DITHER_FSAUTO:
      // CMYK quantizes the separated inks, never the RGB intermediate
      if(piece->pipe->delivery.separation.profile || dt_pipe_is_preview(piece->pipe)
         || dt_pipe_is_thumb(piece->pipe)) return -1;
      switch(piece->pipe->levels & IMAGEIO_CHANNEL_MASK)
      {
        case IMAGEIO_RGB:
          graymode = 0;
          break;
        case IMAGEIO_GRAY:
          graymode = 1;
          break;
      }

      switch(piece->pipe->levels & IMAGEIO_PREC_MASK)
      {
        case IMAGEIO_INT8:
          *levels = 256;
          break;
        case IMAGEIO_INT10:
          *levels = 1024;
          break;
        case IMAGEIO_INT12:
          *levels = 4096;
          break;
        case IMAGEIO_INT16:
          *levels = 65536;
          break;
        case IMAGEIO_BW:
          *levels = 2;
          break;
        case IMAGEIO_INT32:
        case IMAGEIO_FLOAT:
        default:
          graymode = -1;
          break;
      }
      break;
    default:
      __builtin_unreachable();
      break;
  }
  return graymode;
}

static void _resolve(dt_dev_pixelpipe_iop_t *piece, const dt_iop_buffer_dsc_t *input)
{
  dt_iop_dither_data_t *const d = piece->data;
  if(d->dither_type == DITHER_RANDOM)
  {
    // index the full frame so the same pixel gets the same noise in every window
    d->resolved.left = piece->plan.domain.x;
    d->resolved.top = piece->plan.domain.y;
    d->resolved.width = piece->plan.domain.width;
  }
  else if(d->dither_type & POSTERIZE_FLAG)
    d->resolved.steps = d->dither_type - POSTERIZE_FLAG;
  else
  {
    const dt_iop_roi_t *const roi = &piece->processed_roi_in;
    unsigned int levels;
    d->resolved.graymode = _get_dither_parameters(d, piece, roi->scale / piece->iscale, &levels);
    d->resolved.steps = levels - 1;
    d->resolved.paired_rows = dt_pipe_is_fast(piece->pipe) ? (roi->height - 1) & ~1 : 0;
  }
}

int process_halide(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  const dt_iop_dither_data_t *const d = piece->data;
  if(d->dither_type == DITHER_RANDOM)
    return call->backend->dither_random(call->input, d->resolved.left, d->resolved.top,
                                        d->resolved.width, d->amplitude, call->output);

  const float steps = d->resolved.steps;
  const int gray = d->resolved.graymode;
  const gboolean posterize = d->dither_type & POSTERIZE_FLAG;
  if(posterize || gray < 0 || call->input->dim[0].extent < 3 || call->input->dim[1].extent < 3)
    return call->backend->dither_quantize(call->input, steps, 1.f / steps, !posterize, gray, call->output);

  return call->backend->dither_diffuse(call->input, steps, 1.f / steps, gray,
                                       d->resolved.paired_rows, call->output);
}

void gui_changed(dt_iop_module_t *self, GtkWidget *w, void *previous)
{
  dt_iop_dither_params_t *p = self->params;
  dt_iop_dither_gui_data_t *g = self->gui_data;

  if(w == g->dither_type)
  {
    gtk_widget_set_visible(g->damping, p->dither_type == DITHER_RANDOM);
  }
}

void commit_params(
        dt_iop_module_t *self,
        dt_iop_params_t *p1,
        dt_dev_pixelpipe_t *pipe,
        dt_dev_pixelpipe_iop_t *piece)
{
  const dt_iop_dither_params_t *const p = p1;
  dt_iop_dither_data_t *const d = piece->data;
  *d = (dt_iop_dither_data_t){ .dither_type = p->dither_type };
  if(d->dither_type == DITHER_RANDOM)
    d->amplitude = powf(2.f, p->random.damping / 10.f);

  // error diffusion depends on preceding rows and columns outside a viewport
  piece->region = d->dither_type == DITHER_RANDOM || (d->dither_type & POSTERIZE_FLAG)
                  || (d->dither_type == DITHER_FSAUTO && (dt_pipe_is_preview(pipe) || dt_pipe_is_thumb(pipe)))
                    ? DT_DEV_REGION_POINTWISE : DT_DEV_REGION_WHOLE;
}

void init_pipe(dt_iop_module_t *self, dt_dev_pixelpipe_t *pipe, dt_dev_pixelpipe_iop_t *piece)
{
  dt_iop_dither_data_t *const d = calloc(1, sizeof(*d));
  piece->data = d;
  piece->resolve = _resolve;
  piece->resolved = &d->resolved;
  piece->resolved_size = sizeof(d->resolved);
}

void gui_update(dt_iop_module_t *self)
{
  dt_iop_dither_gui_data_t *g = self->gui_data;
  dt_iop_dither_params_t *p = self->params;
#if 0
  dt_bauhaus_slider_set(g->radius, p->random.radius);

  dtgtk_gradient_slider_multivalue_set_value(DTGTK_GRADIENT_SLIDER(g->range), p->random.range[0], 0);
  dtgtk_gradient_slider_multivalue_set_value(DTGTK_GRADIENT_SLIDER(g->range), p->random.range[1], 1);
  dtgtk_gradient_slider_multivalue_set_value(DTGTK_GRADIENT_SLIDER(g->range), p->random.range[2], 2);
  dtgtk_gradient_slider_multivalue_set_value(DTGTK_GRADIENT_SLIDER(g->range), p->random.range[3], 3);
#endif

  gtk_widget_set_visible(g->damping, p->dither_type == DITHER_RANDOM);
}

void gui_init(dt_iop_module_t *self)
{
  dt_iop_dither_gui_data_t *g = IOP_GUI_ALLOC(dither);

  g->damping = dt_bauhaus_slider_from_params(self, "random.damping");
  gtk_widget_set_tooltip_text(g->damping, _("damping level of random dither"));
  dt_bauhaus_slider_set_digits(g->damping, 3);
  dt_bauhaus_slider_set_format(g->damping, " dB");

  g->dither_type = dt_bauhaus_combobox_from_params(self, "dither_type");
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
