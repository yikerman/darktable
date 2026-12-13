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

#include "common/opencl.h"
#include "common/imagebuf.h"
#include "common/iop_profile.h"
#include "control/control.h"
#include "develop/develop.h"
#include "develop/imageop.h"
#include "develop/imageop_math.h"
#include "gui/accelerators.h"
#include "develop/tiling.h"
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

typedef struct dt_iop_overexposed_global_data_t
{
  int kernel_overexposed;
} dt_iop_overexposed_global_data_t;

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
  d->resolved.upper_luminance = d->resolved.upper * pipe->output_headroom;
  // the indicators are UI tones, authored as device values of the window
  for(int k = 0; k < 2; k++)
    copy_pixel(d->resolved.colors[k], dt_iop_overexposed_colors[d->colorscheme][k]);
  dt_ioppr_device_to_output(dev, pipe, d->resolved.colors[0], 2, 1);
}

void process(dt_iop_module_t *self, dt_dev_pixelpipe_iop_t *piece, const void *const ivoid,
             void *const ovoid, const dt_iop_roi_t *const roi_in, const dt_iop_roi_t *const roi_out)
{
  if(!dt_iop_have_required_input_format(4 /*we need full-color pixels*/, piece->module, piece->colors,
                                         ivoid, ovoid, roi_in, roi_out))
    return; // image has been copied through to output and module's trouble flag has been updated

  const dt_iop_overexposed_data_t *const d = piece->data;
  const dt_iop_order_iccprofile_info_t *const work_profile = d->resolved.scope;
  if(!d->resolved.current || !work_profile)
  {
    dt_control_log(_("module overexposed failed in color conversion"));
    piece->process_failed = TRUE;
    return;
  }
  const int ch = 4;
  float *restrict img_tmp = NULL;
  if(!dt_iop_alloc_image_buffers(self, roi_in, roi_out, ch, &img_tmp, 0))
  {
    dt_control_log(_("module overexposed failed in buffer allocation"));
    piece->process_failed = TRUE;
    return;
  }

  const float lower = d->resolved.lower;
  const float upper = d->resolved.upper;
  const float upper_luminance = d->resolved.upper_luminance;
  const float *const upper_color = d->resolved.colors[0];
  const float *const lower_color = d->resolved.colors[1];

  const float *const restrict in = DT_IS_ALIGNED((const float *const restrict)ivoid);
  float *const restrict out = DT_IS_ALIGNED((float *const restrict)ovoid);

  dt_ioppr_transform_image_colorspace_rgb(in, img_tmp, roi_out->width, roi_out->height,
                                          d->resolved.current, work_profile, self->op);

  // flush denormals to zero to avoid performance penalty if there are a lot of near-zero values
  const unsigned int oldMode = dt_mm_enable_flush_zero();

  if(d->resolved.mode == DT_CLIPPING_PREVIEW_ANYRGB)
  {
    // Any of the RGB channels is out of bounds
    DT_OMP_FOR()
    for(size_t k = 0; k < (size_t)ch * roi_out->width * roi_out->height; k += ch)
    {
      dt_aligned_pixel_t light;
      dt_ioppr_decode_rgb(img_tmp + k, light, work_profile);
      if(light[0] >= upper_luminance || light[1] >= upper_luminance || light[2] >= upper_luminance)
      {
        copy_pixel(out + k, upper_color);
      }
      else if(light[0] <= lower && light[1] <= lower && light[2] <= lower)
      {
        copy_pixel(out + k, lower_color);
      }
      else
      {
        copy_pixel(out + k, in + k);
      }
    }
  }

  else if(d->resolved.mode == DT_CLIPPING_PREVIEW_LUMINANCE)
  {
    // Luminance channel is out of bounds
    DT_OMP_FOR()
    for(size_t k = 0; k < (size_t)ch * roi_out->width * roi_out->height; k += ch)
    {
      const float luminance = dt_ioppr_rgb_luminance(img_tmp + k, work_profile);

      if(luminance >= upper_luminance)
      {
        copy_pixel(out + k, upper_color);
      }

      else if(luminance <= lower)
      {
        copy_pixel(out + k, lower_color);
      }
      else
      {
        copy_pixel(out + k, in + k);
      }
    }
  }

  else
  {
    const gboolean show_luminance = d->resolved.mode == DT_CLIPPING_PREVIEW_GAMUT;
    DT_OMP_FOR()
    for(size_t k = 0; k < (size_t)ch * roi_out->width * roi_out->height; k += ch)
    {
      const float *const signal = img_tmp + k;
      dt_aligned_pixel_t light;
      dt_ioppr_decode_rgb(signal, light, work_profile);
      const float luminance = scalar_product(light, work_profile->matrix_in[1]);

      const float *color = in + k;
      if(luminance >= upper_luminance)
      {
        if(show_luminance) color = upper_color;
      }
      else if(luminance <= lower)
      {
        if(show_luminance) color = lower_color;
      }
      else
      {
        dt_aligned_pixel_t saturation;
        for_three_channels(c)
        {
          const float delta = light[c] - luminance;
          saturation[c] = sqrtf(delta * delta / (luminance * luminance + light[c] * light[c]));
        }

        if(saturation[0] > upper || saturation[1] > upper || saturation[2] > upper
           || light[0] >= upper_luminance || light[1] >= upper_luminance || light[2] >= upper_luminance)
          color = upper_color;
        else if(light[0] <= lower && light[1] <= lower && light[2] <= lower)
          color = lower_color;
      }
      copy_pixel(out + k, color);
    }
  }

  dt_mm_restore_flush_zero(oldMode);

  if(piece->pipe->mask_display & DT_DEV_PIXELPIPE_DISPLAY_MASK)
    dt_iop_alpha_copy(ivoid, ovoid, roi_out->width, roi_out->height);

  dt_free_align(img_tmp);
}

#ifdef HAVE_OPENCL
int process_cl(dt_iop_module_t *self, dt_dev_pixelpipe_iop_t *piece, cl_mem dev_in, cl_mem dev_out,
               const dt_iop_roi_t *const roi_in, const dt_iop_roi_t *const roi_out)
{
  const dt_iop_overexposed_data_t *const d = piece->data;
  dt_iop_overexposed_global_data_t *gd = self->global_data;

  cl_int err = DT_OPENCL_DEFAULT_ERROR;
  const int devid = piece->pipe->devid;

  const int ch = piece->colors;
  cl_mem dev_tmp = NULL;
  cl_mem dev_profile_info = NULL;
  cl_mem dev_profile_lut = NULL;
  dt_colorspaces_iccprofile_info_cl_t *profile_info_cl = NULL;
  cl_float *profile_lut_cl = NULL;

  const int width = roi_out->width;
  const int height = roi_out->height;

  const dt_iop_order_iccprofile_info_t *const work_profile = d->resolved.scope;
  if(!d->resolved.current || !work_profile) return DT_OPENCL_PROCESS_CL;

  dev_tmp = dt_opencl_alloc_device(devid, width, height, sizeof(float) * ch);
  if(dev_tmp == NULL)
  {
    err = CL_MEM_OBJECT_ALLOCATION_FAILURE;
    dt_control_log(_("module overexposed failed in buffer allocation"));
    goto error;
  }

  if(!dt_ioppr_transform_image_colorspace_rgb_cl(devid, dev_in, dev_tmp, roi_out->width, roi_out->height,
                                                 d->resolved.current, work_profile, self->op))
  {
    err = DT_OPENCL_PROCESS_CL;
    goto error;
  }

  err = dt_ioppr_build_iccprofile_params_cl(work_profile, devid, &profile_info_cl, &profile_lut_cl,
                                            &dev_profile_info, &dev_profile_lut);
  if(err != CL_SUCCESS) goto error;

  err = dt_opencl_enqueue_kernel_2d_args(devid, gd->kernel_overexposed, width, height,
    CLARG(dev_in), CLARG(dev_out), CLARG(dev_tmp), CLARG(width), CLARG(height),
    CLARG(d->resolved.lower), CLARG(d->resolved.upper), CLARG(d->resolved.upper_luminance),
    CLARG(d->resolved.colors[1]), CLARG(d->resolved.colors[0]),
    CLARG(dev_profile_info), CLARG(dev_profile_lut), CLARG(d->resolved.mode));

error:
  dt_ioppr_free_iccprofile_params_cl(&profile_info_cl, &profile_lut_cl, &dev_profile_info, &dev_profile_lut);
  dt_opencl_release_mem_object(dev_tmp);
  return err;
}
#endif

void tiling_callback(dt_iop_module_t *self, struct dt_dev_pixelpipe_iop_t *piece,
                     const dt_iop_roi_t *roi_in, const dt_iop_roi_t *roi_out,
                     dt_develop_tiling_t *tiling)
{
  tiling->factor = 3.0f;  // in + out + temp
  tiling->factor_cl = 3.0f;
  tiling->maxbuf = 1.0f;
  tiling->maxbuf_cl = 1.0f;
  tiling->overhead = 0;
  tiling->overlap = 0;
  tiling->align = 1;
}


void init_global(dt_iop_module_so_t *self)
{
  const int program = 2; // basic.cl from programs.conf
  dt_iop_overexposed_global_data_t *gd = malloc(sizeof(dt_iop_overexposed_global_data_t));
  self->data = gd;
  gd->kernel_overexposed = dt_opencl_create_kernel(program, "overexposed");
}


void cleanup_global(dt_iop_module_so_t *self)
{
  dt_iop_overexposed_global_data_t *gd = self->data;
  dt_opencl_free_kernel(gd->kernel_overexposed);
  free(self->data);
  self->data = NULL;
}

void commit_params(dt_iop_module_t *self, dt_iop_params_t *p1, dt_dev_pixelpipe_t *pipe,
                   dt_dev_pixelpipe_iop_t *piece)
{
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
