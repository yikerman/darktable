/*
   This file is part of darktable,
   Copyright (C) 2016-2026 darktable developers.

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

#include "common/darktable.h"    // for darktable, darktable_t, dt_alloc_a...
#include "common/image.h"        // for dt_image_t, ::DT_IMAGE_4BAYER
#include "common/imagebuf.h"     // for dt_iop_image_copy_by_size
#include "common/mipmap_cache.h" // for dt_mipmap_buffer_t, dt_mipmap_cach...
#include "common/iop_profile.h"
#include "common/opencl.h"
#include "control/control.h"      // for dt_control_log
#include "develop/develop.h"      // for dt_develop_t, dt_develop_t::(anony...
#include "develop/imageop.h"      // for dt_iop_module_t, dt_iop_roi_t, dt_...
#include "develop/imageop_math.h" // for fcol
#include "develop/pixelpipe.h"    // for dt_dev_pixelpipe_type_t::DT_DEV_PI...
#include "develop/tiling.h"
#include "iop/iop_api.h"          // for dt_iop_params_t
#include <glib/gi18n.h>           // for _
#include <gtk/gtktypes.h>         // for GtkWidget
#include <stdint.h>               // for uint16_t, uint8_t, uint32_t
#include <stdlib.h>               // for size_t, free, NULL, calloc, malloc
#include <string.h>               // for memcpy

DT_MODULE(1)

typedef struct dt_iop_rawoverexposed_t
{
  int dummy;
} dt_iop_rawoverexposed_t;

static const float dt_iop_rawoverexposed_colors[4][4] __attribute__((aligned(64))) = {
  { 1.0f, 0.0f, 0.0f, 1.0f }, // red
  { 0.0f, 1.0f, 0.0f, 1.0f }, // green
  { 0.0f, 0.0f, 1.0f, 1.0f }, // blue
  { 0.0f, 0.0f, 0.0f, 1.0f }  // black
};

typedef struct dt_iop_rawoverexposed_data_t
{
  float threshold;
  dt_dev_rawoverexposed_mode_t mode;
  dt_dev_rawoverexposed_colorscheme_t colorscheme;
  struct
  {
    dt_aligned_pixel_t colors[4];
    unsigned int level;
    gboolean false_color;
  } resolved;
} dt_iop_rawoverexposed_data_t;

typedef struct dt_iop_rawoverexposed_global_data_t
{
  int kernel;
} dt_iop_rawoverexposed_global_data_t;

const char *name()
{
  return _("raw overexposed");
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
  dt_iop_rawoverexposed_data_t *const d = piece->data;
  // compare in the original sensor units, before rawprepare
  const float black = input->rawprepare.raw_black_level;
  d->resolved.level = black + d->threshold * (input->rawprepare.raw_white_point - black);
  d->resolved.false_color = d->mode == DT_DEV_RAWOVEREXPOSED_MODE_FALSECOLOR;
  if(d->resolved.false_color)
    memset(d->resolved.colors, 0, sizeof(d->resolved.colors));
  else
  {
    // the marks are UI tones, authored as device values of the window
    for(int k = 0; k < 4; k++)
    {
      const int index = d->mode == DT_DEV_RAWOVEREXPOSED_MODE_MARK_SOLID ? (int)d->colorscheme : k;
      copy_pixel(d->resolved.colors[k], dt_iop_rawoverexposed_colors[index]);
    }
    dt_ioppr_device_to_output(piece->module->dev, piece->pipe, d->resolved.colors[0], 4, 1);
  }
}

static void _raw_coordinates(const dt_dev_pixelpipe_iop_t *piece, const dt_iop_roi_t *roi,
                             const int row, float *coords)
{
  for(int i = 0; i < roi->width; i++)
  {
    coords[2 * i] = (float)(roi->x + i) / roi->scale;
    coords[2 * i + 1] = (float)(roi->y + row) / roi->scale;
  }
  dt_dev_distort_backtransform_plus(piece->module->dev, piece->pipe, piece->module->iop_order,
                                    DT_DEV_TRANSFORM_DIR_BACK_INCL, coords, roi->width);
}

void process(dt_iop_module_t *self,
             dt_dev_pixelpipe_iop_t *piece,
             const void *const ivoid,
             void *const ovoid,
             const dt_iop_roi_t *const roi_in,
             const dt_iop_roi_t *const roi_out)
{
  const dt_iop_rawoverexposed_data_t *const d = piece->data;

  const dt_image_t *const image = &piece->pipe->image;
  dt_mipmap_buffer_t buf;
  dt_mipmap_cache_get(&buf, image->id, DT_MIPMAP_FULL, DT_MIPMAP_BLOCKING, 'r');
  if(!buf.buf)
  {
    dt_control_log(_("failed to get raw buffer from image `%s'"), image->filename);
    dt_mipmap_cache_release(&buf);
    piece->process_failed = TRUE;
    return;
  }

  size_t stride;
  float *const coords = dt_alloc_perthread_float(2 * roi_out->width, &stride);
  if(!coords)
  {
    dt_mipmap_cache_release(&buf);
    piece->process_failed = TRUE;
    return;
  }

  const uint16_t *const raw = (const uint16_t *)buf.buf;
  float *const restrict out = DT_IS_ALIGNED((float *)ovoid);
  // the original CFA includes the margins removed by rawprepare
  const uint32_t filters = image->buf_dsc.filters;
  dt_iop_image_copy_by_size(ovoid, ivoid, roi_out->width, roi_out->height, piece->colors);

  DT_OMP_FOR()
  for(int j = 0; j < roi_out->height; j++)
  {
    float *const row = dt_get_perthread(coords, stride);
    _raw_coordinates(piece, roi_out, j, row);
    for(int i = 0; i < roi_out->width; i++)
    {
      const int x = (int)row[2 * i];
      const int y = (int)row[2 * i + 1];
      if(x < 0 || y < 0 || x >= buf.width || y >= buf.height) continue;
      if(raw[(size_t)y * buf.width + x] < d->resolved.level) continue;

      const int c = fcol(y, x, filters, image->buf_dsc.xtrans);
      float *const pixel = out + 4 * ((size_t)j * roi_out->width + i);
      if(d->resolved.false_color)
        pixel[c] = 0.f;
      else
        memcpy(pixel, d->resolved.colors[c], 3 * sizeof(float));
    }
  }
  dt_free_align(coords);
  dt_mipmap_cache_release(&buf);
}

#ifdef HAVE_OPENCL
int process_cl(dt_iop_module_t *self, dt_dev_pixelpipe_iop_t *piece, cl_mem dev_in, cl_mem dev_out,
               const dt_iop_roi_t *const roi_in, const dt_iop_roi_t *const roi_out)
{
  const dt_iop_rawoverexposed_data_t *const d = piece->data;
  const dt_iop_rawoverexposed_global_data_t *const gd = self->global_data;
  const dt_image_t *const image = &piece->pipe->image;
  const int devid = piece->pipe->devid;
  const int width = roi_out->width;
  const int height = roi_out->height;
  const uint32_t filters = image->buf_dsc.filters;
  const size_t coordbufsize = (size_t)height * width * 2 * sizeof(float);
  cl_mem dev_raw = NULL;
  cl_mem dev_coord = NULL;
  cl_mem dev_xtrans = NULL;
  float *coordbuf = NULL;
  cl_int err = CL_MEM_OBJECT_ALLOCATION_FAILURE;

  dt_mipmap_buffer_t buf;
  dt_mipmap_cache_get(&buf, image->id, DT_MIPMAP_FULL, DT_MIPMAP_BLOCKING, 'r');
  if(!buf.buf) goto error;

  dev_raw = dt_opencl_copy_host_to_image(devid, buf.buf, buf.width, buf.height, sizeof(uint16_t));
  if(!dev_raw) goto error;
  if(filters == 9u)
  {
    dev_xtrans = dt_opencl_copy_host_to_device_constant(devid, sizeof(image->buf_dsc.xtrans),
                                                        (void *)image->buf_dsc.xtrans);
    if(!dev_xtrans) goto error;
  }

  coordbuf = dt_alloc_aligned(coordbufsize);
  if(!coordbuf) goto error;
  DT_OMP_FOR()
  for(int j = 0; j < height; j++)
    _raw_coordinates(piece, roi_out, j, coordbuf + (size_t)2 * j * width);
  dev_coord = dt_opencl_copy_host_to_device_constant(devid, coordbufsize, coordbuf);
  if(!dev_coord) goto error;

  err = dt_opencl_enqueue_kernel_2d_args(devid, gd->kernel, width, height,
    CLARG(dev_in), CLARG(dev_out), CLARG(dev_coord), CLARG(width), CLARG(height),
    CLARG(dev_raw), CLARG(buf.width), CLARG(buf.height), CLARG(filters), CLARG(dev_xtrans),
    CLARG(d->resolved.level), CLARG(d->resolved.false_color),
    CLARG(d->resolved.colors[0]), CLARG(d->resolved.colors[1]),
    CLARG(d->resolved.colors[2]), CLARG(d->resolved.colors[3]));
error:
  dt_opencl_release_mem_object(dev_xtrans);
  dt_opencl_release_mem_object(dev_coord);
  dt_free_align(coordbuf);
  dt_opencl_release_mem_object(dev_raw);
  dt_mipmap_cache_release(&buf);
  return err;
}
#endif

void tiling_callback(dt_iop_module_t *self, dt_dev_pixelpipe_iop_t *piece,
                     const dt_iop_roi_t *roi_in, const dt_iop_roi_t *roi_out,
                     dt_develop_tiling_t *tiling)
{
  const dt_image_t *const image = &piece->pipe->image;
  // the full sensor image stays live on the device alongside the tile
  tiling->factor = 2.5f;  // in + out + coordinates
  tiling->maxbuf = 1.0f;
  tiling->overhead = (size_t)image->width * image->height * sizeof(uint16_t);
  tiling->overlap = 0;
  tiling->align = 1;
}

void commit_params(dt_iop_module_t *self, dt_iop_params_t *p1, dt_dev_pixelpipe_t *pipe,
                   dt_dev_pixelpipe_iop_t *piece)
{
  const dt_image_t *const image = &pipe->image;
  const dt_develop_t *const dev = self->dev;
  piece->enabled = dt_pipe_is_full(pipe) && dev->gui_attached && dev->rawoverexposed.enabled
    && !(image->flags & DT_IMAGE_4BAYER) && image->buf_dsc.datatype == TYPE_UINT16
    && image->buf_dsc.filters;
  if(!piece->enabled) return;
  dt_iop_rawoverexposed_data_t *const d = piece->data;
  d->threshold = dev->rawoverexposed.threshold;
  d->mode = dev->rawoverexposed.mode;
  d->colorscheme = dev->rawoverexposed.colorscheme;
}

void init_global(dt_iop_module_so_t *self)
{
  const int program = 2; // basic.cl from programs.conf
  self->data = malloc(sizeof(dt_iop_rawoverexposed_global_data_t));
  dt_iop_rawoverexposed_global_data_t *gd = self->data;
  gd->kernel = dt_opencl_create_kernel(program, "rawoverexposed");
}


void cleanup_global(dt_iop_module_so_t *self)
{
  dt_iop_rawoverexposed_global_data_t *gd = self->data;
  dt_opencl_free_kernel(gd->kernel);
  free(self->data);
  self->data = NULL;
}

void init_pipe(dt_iop_module_t *self, dt_dev_pixelpipe_t *pipe, dt_dev_pixelpipe_iop_t *piece)
{
  dt_iop_rawoverexposed_data_t *const d = dt_calloc1_align_type(dt_iop_rawoverexposed_data_t);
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
  self->params = calloc(1, sizeof(dt_iop_rawoverexposed_t));
  self->default_params = calloc(1, sizeof(dt_iop_rawoverexposed_t));
  self->hide_enable_button = TRUE;
  self->default_enabled = TRUE;
  self->params_size = sizeof(dt_iop_rawoverexposed_t);
  self->gui_data = NULL;
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

