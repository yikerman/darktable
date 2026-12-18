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
#include "common/mipmap_cache.h" // for dt_mipmap_buffer_t, dt_mipmap_cach...
#include "common/iop_profile.h"
#include "halide/kernels.h"
#include "control/control.h"      // for dt_control_log
#include "develop/develop.h"      // for dt_develop_t, dt_develop_t::(anony...
#include "develop/imageop.h"      // for dt_iop_module_t, dt_iop_roi_t, dt_...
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
  dt_hash_t key;
  dt_halide_buffer_t *markers;
  dt_dev_rawoverexposed_mode_t mode;
  dt_dev_rawoverexposed_colorscheme_t colorscheme;
  struct
  {
    dt_aligned_pixel_t colors[4];
    unsigned int level;
    gboolean false_color;
  } resolved;
} dt_iop_rawoverexposed_data_t;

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
  dt_dev_pixelpipe_transform(piece->pipe, TRUE, piece->iop_order,
                             DT_DEV_TRANSFORM_DIR_BACK_INCL, coords, roi->width);
}

// the coordinate transform and the original sensor live on the host. Only the
// CFA marker plane needs to follow the rendered image to the display
static int _raw_markers(const dt_dev_pixelpipe_iop_t *piece, const dt_iop_roi_t *roi,
                        halide_buffer_t *markers)
{
  const dt_iop_rawoverexposed_data_t *const d = piece->data;
  const dt_image_t *const image = &piece->pipe->image;
  dt_mipmap_buffer_t buf;
  dt_mipmap_cache_get(&buf, image->id, DT_MIPMAP_FULL, DT_MIPMAP_BLOCKING, 'r');
  if(!buf.buf)
  {
    dt_control_log(_("failed to get raw buffer from image `%s'"), image->filename);
    dt_mipmap_cache_release(&buf);
    return halide_error_code_generic_error;
  }

  int err = halide_error_code_out_of_memory;
  float *const coords = dt_alloc_align_float((size_t)2 * roi->width * roi->height);
  if(coords)
  {
    DT_OMP_FOR()
    for(int y = 0; y < roi->height; ++y)
      _raw_coordinates(piece, roi, y, coords + (size_t)2 * roi->width * y);

    const dt_iop_roi_t domain = { 0, 0, buf.width, buf.height, 1.f };
    dt_halide_buffer_t raw, points;
    dt_halide_bind_image(&raw, &domain, buf.buf, &image->buf_dsc);
    dt_halide_bind_channels(&points, roi, coords, 2);
    uint32_t xt[3] = { 0 };
    if(image->buf_dsc.filters == 9) dt_halide_pack_xtrans(xt, image->buf_dsc.xtrans);
    err = dt_halide_backend(NULL)->raw_clipping(&raw.buffer, &points.buffer, image->buf_dsc.filters,
                                                xt[0], xt[1], xt[2], d->resolved.level, markers);
    dt_free_align(coords);
  }
  dt_mipmap_cache_release(&buf);
  return err;
}

int process_halide(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  dt_iop_rawoverexposed_data_t *const d = piece->data;
  const halide_dimension_t *const dim = call->output->dim;
  const dt_iop_roi_t roi = { dim[0].min, dim[1].min, dim[0].extent, dim[1].extent,
                             piece->processed_roi_out.scale };
  // the sensor threshold fixes the markers. UI colors only affect their display
  dt_hash_t key = dt_hash(piece->plan.geometry, &d->resolved.level, sizeof(d->resolved.level));
  key = dt_hash(key, &roi, sizeof(roi));
  if(!d->markers || d->key != key)
  {
    g_clear_pointer(&d->markers, dt_halide_free);
    d->markers = dt_halide_alloc_image(dt_halide_backend(NULL), &roi, &piece->pipe->image.buf_dsc);
    if(!d->markers) return halide_error_code_out_of_memory;
    const int err = _raw_markers(piece, &roi, &d->markers->buffer);
    if(err)
    {
      g_clear_pointer(&d->markers, dt_halide_free);
      return err;
    }
    d->markers->buffer.flags = halide_buffer_flag_host_dirty;
    d->key = key;
  }
  const float *const last = d->resolved.colors[3];
  return call->backend->rawoverexposed(call->input, &d->markers->buffer, DT_HALIDE_MATRIX(d->resolved.colors),
                                        last[0], last[1], last[2], d->resolved.false_color, call->output);
}

void tiling_callback(dt_iop_module_t *self, dt_dev_pixelpipe_iop_t *piece,
                     const dt_iop_roi_t *roi_in, const dt_iop_roi_t *roi_out,
                     dt_develop_tiling_t *tiling)
{
  default_tiling_callback(self, piece, roi_in, roi_out, tiling);
  tiling->factor += .625f;
}

static void _clear_markers(dt_dev_pixelpipe_iop_t *piece)
{
  dt_iop_rawoverexposed_data_t *const d = piece->data;
  g_clear_pointer(&d->markers, dt_halide_free);
}

void commit_params(dt_iop_module_t *self, dt_iop_params_t *p1, dt_dev_pixelpipe_t *pipe,
                   dt_dev_pixelpipe_iop_t *piece)
{
  const dt_image_t *const image = &pipe->image;
  const dt_develop_t *const dev = self->dev;
  piece->enabled = dt_pipe_is_full(pipe) && dev->gui_attached && dev->rawoverexposed.enabled
    && !(image->flags & DT_IMAGE_4BAYER) && image->buf_dsc.datatype == TYPE_UINT16
    && image->buf_dsc.filters;
  if(!piece->enabled)
  {
    _clear_markers(piece);
    return;
  }
  dt_iop_rawoverexposed_data_t *const d = piece->data;
  piece->region = DT_DEV_REGION_POINTWISE;
  d->threshold = dev->rawoverexposed.threshold;
  d->mode = dev->rawoverexposed.mode;
  d->colorscheme = dev->rawoverexposed.colorscheme;
}

void init_pipe(dt_iop_module_t *self, dt_dev_pixelpipe_t *pipe, dt_dev_pixelpipe_iop_t *piece)
{
  dt_iop_rawoverexposed_data_t *const d = dt_calloc1_align_type(dt_iop_rawoverexposed_data_t);
  piece->data = d;
  piece->resolve = _resolve;
  piece->release_device = _clear_markers;
  piece->resolved = &d->resolved;
  piece->resolved_size = sizeof(d->resolved);
}

void cleanup_pipe(dt_iop_module_t *self, dt_dev_pixelpipe_t *pipe, dt_dev_pixelpipe_iop_t *piece)
{
  _clear_markers(piece);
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

