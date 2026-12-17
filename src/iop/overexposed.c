/*
    This file is part of darktable,
    Copyright (C) 2010-2024 darktable developers.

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

#include <stdlib.h>
#include <cairo.h>

#include "common/imagebuf.h"
#include "common/iop_profile.h"
#include "control/control.h"
#include "develop/develop.h"
#include "develop/imageop.h"
#include "gui/accelerators.h"
#include "develop/tiling.h"
#include "halide/trc.h"
#include "iop/iop_api.h"

DT_MODULE(3)

typedef struct dt_iop_overexposed_data_t
{
  dt_dev_overexposed_colorscheme_t colorscheme;
  struct
  {
    dt_aligned_pixel_t colors[2];
    const dt_iop_order_iccprofile_info_t *current, *scope;
    dt_clipping_preview_mode_t mode;
    float lower, upper, upper_luminance;
  } resolved;
} dt_iop_overexposed_data_t;

static const float DT_ALIGNED_ARRAY dt_iop_overexposed_colors[][2][4]
    = { {
          { 0.0f, 0.0f, 0.0f, 1.0f }, // black
          { 1.0f, 1.0f, 1.0f, 1.0f }  // white
        },
        {
          { 1.0f, 0.0f, 0.0f, 1.0f }, // red
          { 0.0f, 0.0f, 1.0f, 1.0f }  // blue
        },
        {
          { 0.371f, 0.434f, 0.934f, 1.0f }, // purple (#5f6fef)
          { 0.512f, 0.934f, 0.371f, 1.0f }  // green  (#83ef5f)
        } };

typedef struct dt_iop_overexposed_t
{
  int dummy;
} dt_iop_overexposed_t;

const char *name()
{
  return _("overexposed");
}

int default_group()
{
  return IOP_GROUP_BASIC | IOP_GROUP_TECHNICAL;
}

int flags()
{
  return IOP_FLAGS_ALLOW_TILING | IOP_FLAGS_HIDDEN | IOP_FLAGS_ONE_INSTANCE | IOP_FLAGS_NO_HISTORY_STACK;
}

dt_iop_colorspace_type_t default_colorspace(dt_iop_module_t *self,
                                            dt_dev_pixelpipe_t *pipe,
                                            dt_dev_pixelpipe_iop_t *piece)
{
  return IOP_CS_RGB;
}

static int _mark(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call, halide_buffer_t *signal)
{
  const dt_iop_overexposed_data_t *const d = piece->data;
  const dt_iop_order_iccprofile_info_t *const scope = d->resolved.scope;
  const int transfer = dt_colorspaces_hdr_transfer(scope->type);
  const float *const high = d->resolved.colors[0], *const low = d->resolved.colors[1];
  const int mask = piece->pipe->mask_display & DT_DEV_PIXELPIPE_DISPLAY_MASK;
#define CLIPPING_ARGS call->input, DT_HALIDE_RGB(scope->matrix_in[1]), d->resolved.lower, \
                      d->resolved.upper, d->resolved.upper_luminance, DT_HALIDE_RGB(high), high[3], \
                      DT_HALIDE_RGB(low), low[3], d->resolved.mode, mask
  if(signal)
    return call->backend->overexposed_scope(CLIPPING_ARGS, signal, call->output);
  if(!transfer && scope->nonlinearlut)
  {
    const dt_halide_trc_t trc = dt_halide_trc(DT_HALIDE_RGB(scope->lut_in), scope->lutsize);
    const int err = call->backend->overexposed_trc(
      CLIPPING_ARGS, DT_HALIDE_TRC(trc, scope->unbounded_coeffs_in), call->output);
    dt_halide_trc_free(trc);
    return err;
  }
  return call->backend->overexposed(CLIPPING_ARGS, transfer, call->output);
#undef CLIPPING_ARGS
}

int process_halide(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  return _mark(piece, call, NULL);
}

static void _resolve(dt_dev_pixelpipe_iop_t *piece, const dt_iop_buffer_dsc_t *input)
{
  dt_iop_overexposed_data_t *const d = piece->data;
  const dt_dev_pixelpipe_t *const pipe = piece->pipe;
  dt_develop_t *const dev = piece->module->dev;
  // measure this render in the scope encoding, including a LUT output profile
  const dt_color_encoding_t *const encoding = &pipe->output_encoding;
  d->resolved.current = dt_ioppr_add_profile_info_for_content(dev, encoding->type, encoding->filename,
                                                              encoding->profile, DT_INTENT_RELATIVE_COLORIMETRIC);
  d->resolved.scope = dt_ioppr_get_scope_profile_info(dev, encoding);
  // only a nonmatrix output needs a separate LittleCMS conversion to the scope profile
  piece->process_halide = d->resolved.current && d->resolved.current == d->resolved.scope
    ? process_halide : NULL;
  d->resolved.upper_luminance = d->resolved.upper * pipe->output_headroom;
  // the indicators are UI tones, authored as device values of the window
  for(int k = 0; k < 2; k++)
    copy_pixel(d->resolved.colors[k], dt_iop_overexposed_colors[d->colorscheme][k]);
  dt_ioppr_device_to_output(dev, pipe, d->resolved.colors[0], 2, 1);
}

void process(dt_iop_module_t *self, dt_dev_pixelpipe_iop_t *piece, const void *const ivoid,
             void *const ovoid, const dt_iop_roi_t *const roi_in, const dt_iop_roi_t *const roi_out)
{
  if(piece->process_halide)
  {
    dt_iop_process_halide_cpu(self, piece, ivoid, ovoid, roi_in, roi_out);
    return;
  }

  const dt_iop_overexposed_data_t *const d = piece->data;
  if(!d->resolved.current || !d->resolved.scope)
  {
    dt_control_log(_("module overexposed failed in color conversion"));
    piece->process_failed = TRUE;
    return;
  }
  float *scope = NULL;
  if(!dt_iop_alloc_image_buffers(self, roi_in, roi_out, 4, &scope, 0))
  {
    dt_control_log(_("module overexposed failed in buffer allocation"));
    piece->process_failed = TRUE;
    return;
  }

  dt_ioppr_transform_image_colorspace_rgb(ivoid, scope, roi_out->width, roi_out->height,
                                          d->resolved.current, d->resolved.scope, self->op);
  dt_halide_buffer_t src, dst, signal;
  dt_halide_bind(&src, roi_in, (void *)ivoid);
  dt_halide_bind(&dst, roi_out, ovoid);
  dt_halide_bind(&signal, roi_out, scope);
  const dt_halide_call_t call = { dt_halide_backend(NULL), &src.buffer, &dst.buffer };
  piece->process_failed = _mark(piece, &call, &signal.buffer) != 0;
  dt_free_align(scope);
}

void tiling_callback(dt_iop_module_t *self, dt_dev_pixelpipe_iop_t *piece,
                     const dt_iop_roi_t *roi_in, const dt_iop_roi_t *roi_out,
                     dt_develop_tiling_t *tiling)
{
  default_tiling_callback(self, piece, roi_in, roi_out, tiling);
  if(!piece->process_halide) tiling->factor += 1.f;
}

void commit_params(dt_iop_module_t *self, dt_iop_params_t *p1, dt_dev_pixelpipe_t *pipe,
                   dt_dev_pixelpipe_iop_t *piece)
{
  piece->region = DT_DEV_REGION_POINTWISE;
  const dt_develop_t *const dev = self->dev;
  piece->enabled = dt_pipe_is_full(pipe) && dev->gui_attached && dev->overexposed.enabled;
  if(!piece->enabled) return;
  dt_iop_overexposed_data_t *const d = piece->data;
  d->colorscheme = dev->overexposed.colorscheme;
  d->resolved.mode = dev->overexposed.mode;
  d->resolved.lower = exp2f(fminf(dev->overexposed.lower, -4.f));
  d->resolved.upper = dev->overexposed.upper / 100.f;
}

void init_pipe(dt_iop_module_t *self, dt_dev_pixelpipe_t *pipe, dt_dev_pixelpipe_iop_t *piece)
{
  dt_iop_overexposed_data_t *const d = dt_calloc1_align_type(dt_iop_overexposed_data_t);
  piece->data = d;
  piece->resolve = _resolve;
  piece->resolved = &d->resolved;
  piece->resolved_size = sizeof(d->resolved);
}

void cleanup_pipe(dt_iop_module_t *self, dt_dev_pixelpipe_t *pipe, dt_dev_pixelpipe_iop_t *piece)
{
  dt_free_align(piece->data);
  piece->data = NULL;
}

void init(dt_iop_module_t *self)
{
  self->params = calloc(1, sizeof(dt_iop_overexposed_t));
  self->default_params = calloc(1, sizeof(dt_iop_overexposed_t));
  self->hide_enable_button = TRUE;
  self->default_enabled = TRUE;
  self->params_size = sizeof(dt_iop_overexposed_t);
  self->gui_data = NULL;
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
