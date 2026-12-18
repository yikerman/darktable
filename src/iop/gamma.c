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

#include <stdlib.h>

#include "common/colorspaces_inline_conversions.h"
#include "common/imagebuf.h"
#include "common/iop_profile.h"
#include "develop/develop.h"
#include "develop/imageop.h"
#include "halide/kernels.h"
#include "iop/iop_api.h"

DT_MODULE_INTROSPECTION(1, dt_iop_gamma_params_t)


typedef struct dt_iop_gamma_params_t
{
  float gamma, linear;
} dt_iop_gamma_params_t;

const char *name()
{
  return C_("modulename", "display encoding");
}

int default_group()
{
  return IOP_GROUP_COLOR | IOP_GROUP_TECHNICAL;
}

int flags()
{
  return IOP_FLAGS_HIDDEN | IOP_FLAGS_ONE_INSTANCE | IOP_FLAGS_FENCE | IOP_FLAGS_UNSAFE_COPY;
}

dt_iop_colorspace_type_t default_colorspace(dt_iop_module_t *self,
                                            dt_dev_pixelpipe_t *pipe,
                                            dt_dev_pixelpipe_iop_t *piece)
{
  return IOP_CS_RGB;
}


static dt_dev_pixelpipe_display_mask_t _display(const dt_dev_pixelpipe_t *pipe)
{
  const dt_dev_pixelpipe_display_mask_t display = pipe->mask_display;
  if((display & DT_DEV_PIXELPIPE_DISPLAY_CHANNEL) && (display & DT_DEV_PIXELPIPE_DISPLAY_ANY))
  {
    const int channel = display & DT_DEV_PIXELPIPE_DISPLAY_ANY & ~DT_DEV_PIXELPIPE_DISPLAY_OUTPUT;
    return pipe->view.false_color && channel ? channel : DT_DEV_PIXELPIPE_DISPLAY_GRAY;
  }
  if(display & DT_DEV_PIXELPIPE_DISPLAY_MASK) return DT_DEV_PIXELPIPE_DISPLAY_MASK;
  return display == DT_DEV_PIXELPIPE_DISPLAY_PASSTHRU ? display : DT_DEV_PIXELPIPE_DISPLAY_NONE;
}

int process_halide(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  const dt_dev_pixelpipe_t *const pipe = piece->pipe;
  const dt_dev_pixelpipe_display_mask_t view = _display(pipe);
  if(view == DT_DEV_PIXELPIPE_DISPLAY_NONE || view == DT_DEV_PIXELPIPE_DISPLAY_PASSTHRU)
    return call->backend->gamma(call->input, view == DT_DEV_PIXELPIPE_DISPLAY_NONE && pipe->output_clip,
                                view == DT_DEV_PIXELPIPE_DISPLAY_NONE && dt_pipe_gamut_marks(pipe),
                                call->output);

  const dt_colormatrix_t *const to_rgb = view == DT_DEV_PIXELPIPE_DISPLAY_JzCzhz_hz
    ? &xyz_to_rec709_d65_transposed : &xyz_to_srgb_transposed;
  return call->backend->gamma_view(call->input, view, pipe->mask_display & DT_DEV_PIXELPIPE_DISPLAY_MASK,
                                   pipe->view.mask_mix, DT_HALIDE_MATRIX(*to_rgb), call->output);
}

void process(dt_iop_module_t *self, dt_dev_pixelpipe_iop_t *piece,
             const void *const ivoid, void *const ovoid,
             const dt_iop_roi_t *const roi_in, const dt_iop_roi_t *const roi_out)
{
  const dt_dev_pixelpipe_t *const pipe = piece->pipe;
  const dt_dev_pixelpipe_display_mask_t view = _display(pipe);
  const int w = roi_out->width, h = roi_out->height;
  const size_t npixels = (size_t)w * h;
  float *device = NULL;
  // the gray under the mask comes from the image in the window's encoding
  if(view == DT_DEV_PIXELPIPE_DISPLAY_MASK)
  {
    device = dt_alloc_align_float(4 * npixels);
    if(!device)
    {
      piece->process_failed = TRUE;
      return;
    }
    dt_iop_image_copy(device, ivoid, 4 * npixels);
    dt_ioppr_output_to_device(self->dev, pipe, device, w, h);
  }

  dt_iop_process_halide_cpu(self, piece, device ? device : ivoid, ovoid, roi_in, roi_out);
  dt_free_align(device);
  if(piece->process_failed || view == DT_DEV_PIXELPIPE_DISPLAY_NONE) return;

  // the window's UI tones are device values. Clip only after conversion to the output encoding
  dt_ioppr_device_to_output(self->dev, pipe, ovoid, w, h);
  if(pipe->output_clip) dt_dev_pixelpipe_clip_output(ovoid, ovoid, npixels);
}

void commit_params(dt_iop_module_t *self, dt_iop_params_t *params,
                   dt_dev_pixelpipe_t *pipe, dt_dev_pixelpipe_iop_t *piece)
{
  // mask displays are excluded from reuse. The normal display conversion is pointwise
  piece->region = DT_DEV_REGION_POINTWISE;
}

void init(dt_iop_module_t *self)
{
  self->params = calloc(1, sizeof(dt_iop_gamma_params_t));
  self->default_params = calloc(1, sizeof(dt_iop_gamma_params_t));
  self->params_size = sizeof(dt_iop_gamma_params_t);
  self->gui_data = NULL;
  self->hide_enable_button = TRUE;
  self->default_enabled = TRUE;
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
