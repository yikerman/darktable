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

typedef struct dt_preview_adjustment_t
{
  dt_preview_adjust_t adjust;
  int channel;
  gboolean selected;
  dt_pickerbox_t box;
} dt_preview_adjustment_t;

void dt_preview_map_box(const dt_dev_pixelpipe_iop_t *piece, const gboolean output,
                        const dt_pickerbox_t box, dt_pickerbox_t points)
{
  const dt_dev_pixelpipe_t *const pipe = piece->pipe;
  const dt_iop_roi_t *const roi = output ? &piece->processed_roi_out : &piece->processed_roi_in;
  for(int k = 0; k < 8; k += 2)
  {
    points[k] = box[k] * pipe->processed_width;
    points[k+1] = box[k+1] * pipe->processed_height;
  }
  dt_dev_pixelpipe_transform(pipe, TRUE, piece->iop_order,
                             output ? DT_DEV_TRANSFORM_DIR_FORW_EXCL : DT_DEV_TRANSFORM_DIR_FORW_INCL,
                             points, 4);
  for(int k = 0; k < 8; k += 2)
  {
    points[k] = points[k] * roi->scale - roi->x;
    points[k+1] = points[k+1] * roi->scale - roi->y;
  }
}

static gboolean _adjustment_box(const dt_preview_adjustment_t *a, const dt_dev_pixelpipe_iop_t *piece, int *box)
{
  const dt_iop_roi_t *const roi = &piece->processed_roi_in;
  box[0] = box[1] = 0;
  box[2] = roi->width - 1;
  box[3] = roi->height - 1;
  if(!a->selected) return TRUE;

  dt_pickerbox_t points DT_ALIGNED_ARRAY;
  dt_preview_map_box(piece, FALSE, a->box, points);
  for(int c = 0; c < 2; c++)
  {
    float low = points[c], high = points[c];
    for(int k = c + 2; k < 8; k += 2)
    {
      low = fminf(low, points[k]);
      high = fmaxf(high, points[k]);
    }
    if(high < 0.f || low >= box[c+2] + 1) return FALSE;
    box[c] = MAX(0.f, low);
    box[c+2] = MIN(box[c+2], high);
  }
  return TRUE;
}

static GBytes *_measure_adjustment(const dt_dev_pixelpipe_iop_t *piece, dt_halide_buffer_t *image,
                                   const dt_iop_params_t *params, const void *request)
{
  const dt_preview_adjustment_t *const a = request;
  const size_t size = piece->module->params_size;
  void *const proposal = dt_alloc_aligned(size);
  if(!proposal) return NULL;
  memcpy(proposal, params, size);
  int box[4];
  if(_adjustment_box(a, piece, box) && a->adjust(piece, image, box, a->channel, proposal))
  {
    dt_free_align(proposal);
    return NULL;
  }
  return g_bytes_new_with_free_func(proposal, size, dt_free_align_ptr, proposal);
}

static void _apply_adjustment(dt_iop_module_t *module, const void *request, GBytes *result)
{
  const void *const proposal = g_bytes_get_data(result, NULL);
  if(!memcmp(module->params, proposal, module->params_size)) return;
  memcpy(module->params, proposal, module->params_size);
  dt_dev_add_history_item(module->dev, module, TRUE);
  if(module->gui_data) dt_iop_gui_update(module);
}

void dt_preview_request_adjustment(dt_iop_module_t *module, const float *box,
                                   const int channel, dt_preview_adjust_t adjust)
{
  dt_preview_adjustment_t a = { .adjust = adjust, .channel = channel, .selected = box != NULL };
  if(box)
  {
    float width, height;
    if(!dt_dev_get_preview_size(module->dev, &width, &height)) return;
    for(int k = 0; k < 4; k++)
    {
      a.box[2*k] = box[2 * (k % 2)] / width;
      a.box[2*k+1] = box[2 * (k / 2) + 1] / height;
    }
  }
  dt_preview_request_measurement(module, FALSE, &a, sizeof(a), _measure_adjustment, _apply_adjustment);
}

void dt_preview_data_alloc(dt_preview_data_t *pd, dt_iop_module_t *module)
{
  *pd = (dt_preview_data_t){ .module = module };
  module->preview_data = pd;
  module->readout_pipe = DT_DEV_PIXELPIPE_PREVIEW;
}

void dt_preview_data_free(dt_preview_data_t *pd)
{
  pd->module->preview_data = NULL;
  g_clear_pointer(&pd->value, g_bytes_unref);
  *pd = (dt_preview_data_t){ 0 };
}

void dt_dev_readout_free(gpointer data)
{
  dt_dev_readout_t *const plane = data;
  g_bytes_unref(plane->value);
  g_free(plane);
}

void dt_dev_pixelpipe_record_result(dt_dev_pixelpipe_iop_t *piece, const void *data, const size_t size)
{
  g_clear_pointer(&piece->readout, dt_dev_readout_free);
  piece->readout = g_new0(dt_dev_readout_t, 1);
  piece->readout->module = piece->module;
  piece->readout->hash = dt_dev_pixelpipe_piece_hash(piece, &piece->processed_roi_out, TRUE);
  piece->readout->value = g_bytes_new(data, size);
}

void dt_preview_data_record(dt_dev_pixelpipe_iop_t *piece, float *pixels,
                            const size_t width, const size_t height, const size_t components)
{
  g_clear_pointer(&piece->readout, dt_dev_readout_free);
  piece->readout = g_new(dt_dev_readout_t, 1);
  *piece->readout = (dt_dev_readout_t){
    .module = piece->module,
    .hash = dt_dev_pixelpipe_piece_hash(piece, &piece->processed_roi_out, TRUE),
    .iop_order = piece->iop_order, .roi = piece->processed_roi_in,
    .width = width, .height = height, .components = components,
    .value = g_bytes_new_with_free_func(pixels, width * height * components * sizeof(float),
                                         dt_free_align_ptr, pixels)
  };
}

void dt_preview_data_apply(dt_preview_data_t *pd, const dt_dev_readout_t *plane)
{
  pd->frame_width = plane->frame_width;
  pd->frame_height = plane->frame_height;
  pd->iop_order = plane->iop_order;
  pd->roi = plane->roi;
  if(pd->value == plane->value
     || (!plane->components && pd->value && g_bytes_equal(pd->value, plane->value))) return;
  g_clear_pointer(&pd->value, g_bytes_unref);
  pd->value = g_bytes_ref(plane->value);
  pd->buf = plane->components ? g_bytes_get_data(pd->value, NULL) : NULL;
  pd->width = plane->width;
  pd->height = plane->height;
  pd->components = plane->components;
  if(pd->changed) pd->changed(pd->module);
}

void dt_preview_data_invalidate(dt_preview_data_t *pd)
{
  if(!pd->value) return;
  g_bytes_unref(pd->value);
  *pd = (dt_preview_data_t){ .module = pd->module, .changed = pd->changed };
  if(pd->changed) pd->changed(pd->module);
}

gboolean dt_preview_data_is_fresh(const dt_preview_data_t *pd)
{
  if(!pd->value) return FALSE;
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
