/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    darktable is free software: you can redistribute it and/or modify
    it under the terms of the GNU Lesser General Public License as published by
    the Free Software Foundation, either version 3 of the License, or
    (at your option) any later version.

    darktable is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU Lesser General Public License for more details.

    You should have received a copy of the GNU Lesser General Public License
    along with darktable.  If not, see <http://www.gnu.org/licenses/>.
*/

#include "develop/preview_data.h"
#include "develop/frame.h"

void dt_preview_data_alloc(dt_preview_data_t *pd, dt_iop_module_t *module)
{
  *pd = (dt_preview_data_t){ .module = module };
  module->preview_data = pd;
}

void dt_preview_data_free(dt_preview_data_t *pd)
{
  pd->module->preview_data = NULL;
  g_clear_pointer(&pd->pixels, g_bytes_unref);
  *pd = (dt_preview_data_t){ 0 };
}

void dt_preview_plane_free(gpointer data)
{
  dt_preview_plane_t *const plane = data;
  g_bytes_unref(plane->pixels);
  g_free(plane);
}

void dt_preview_data_record(dt_dev_pixelpipe_iop_t *piece, float *pixels,
                            const size_t width, const size_t height, const size_t components)
{
  g_clear_pointer(&piece->preview, dt_preview_plane_free);
  piece->preview = g_new(dt_preview_plane_t, 1);
  *piece->preview = (dt_preview_plane_t){
    .module = piece->module,
    .hash = dt_dev_pixelpipe_piece_hash(piece, &piece->processed_roi_out, TRUE),
    .iop_order = piece->iop_order, .roi = piece->processed_roi_in,
    .width = width, .height = height, .components = components,
    .pixels = g_bytes_new_with_free_func(pixels, width * height * components * sizeof(float),
                                         dt_free_align_ptr, pixels)
  };
}

void dt_preview_data_apply(dt_preview_data_t *pd, const dt_preview_plane_t *plane)
{
  if(pd->pixels == plane->pixels) return;
  g_clear_pointer(&pd->pixels, g_bytes_unref);
  pd->pixels = g_bytes_ref(plane->pixels);
  pd->buf = g_bytes_get_data(pd->pixels, NULL);
  pd->iop_order = plane->iop_order;
  pd->roi = plane->roi;
  pd->width = plane->width;
  pd->height = plane->height;
  pd->components = plane->components;
  if(pd->changed) pd->changed(pd->module);
}

void dt_preview_data_invalidate(dt_preview_data_t *pd)
{
  if(!pd->buf) return;
  g_bytes_unref(pd->pixels);
  *pd = (dt_preview_data_t){ .module = pd->module, .changed = pd->changed };
  if(pd->changed) pd->changed(pd->module);
}

gboolean dt_preview_data_is_fresh(const dt_preview_data_t *pd)
{
  if(!pd->buf) return FALSE;
  const dt_develop_t *const dev = pd->module->dev;
  dt_dev_pixelpipe_t *const pipe = dev->preview_pipe;
  dt_pthread_mutex_lock(&pipe->backbuf_mutex);
  const gboolean current = dt_pipe_status(pipe) == DT_DEV_PIXELPIPE_VALID
    && pipe->output_imgid == dev->image_storage.id && !pipe->observations;
  dt_pthread_mutex_unlock(&pipe->backbuf_mutex);
  return current;
}

gboolean dt_preview_data_position(const dt_preview_data_t *pd, const float x, const float y,
                                  size_t *px, size_t *py)
{
  if(!pd->buf || !(x >= 0.f && x < 1.f && y >= 0.f && y < 1.f)) return FALSE;
  dt_develop_t *const dev = pd->module->dev;
  dt_dev_pixelpipe_t *const pipe = dev->preview_pipe;
  // the plane lives independently of the pipe, its inverse transforms do not
  if(dt_pthread_mutex_trylock(&pipe->mutex)) return FALSE;
  gboolean mapped = FALSE;
  if(dt_preview_data_is_fresh(pd))
  {
    const dt_frame_geometry_t *const frame = dt_frame_geometry(pipe->frame);
    float point[2] DT_ALIGNED_ARRAY = { floorf(x * frame->width) / frame->scale,
                                        floorf(y * frame->height) / frame->scale };
    dt_dev_pixelpipe_transform(pipe, TRUE, pd->iop_order, DT_DEV_TRANSFORM_DIR_FORW_INCL, point, 1);
    const float u = point[0] * pd->roi.scale - pd->roi.x;
    const float v = point[1] * pd->roi.scale - pd->roi.y;
    mapped = u >= 0.f && u < pd->width && v >= 0.f && v < pd->height;
    if(mapped)
    {
      *px = (size_t)u;
      *py = (size_t)v;
    }
  }
  dt_pthread_mutex_unlock(&pipe->mutex);
  return mapped;
}

gboolean dt_preview_data_get(const dt_preview_data_t *pd, const size_t x, const size_t y,
                             const size_t comp, float *value)
{
  if(x >= pd->width || y >= pd->height || comp >= pd->components) return FALSE;
  *value = pd->buf[(y * pd->width + x) * pd->components + comp];
  return TRUE;
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
