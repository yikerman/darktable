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

#include "common/color_picker.h"
#include "common/colorspaces.h"
#include "common/histogram.h"
#include "common/opencl.h"
#include "common/iop_order.h"
#include "common/imagebuf.h"
#include "control/control.h"
#include "control/signal.h"
#include "develop/blend.h"
#include "develop/format.h"
#include "develop/frame.h"
#include "develop/preview_data.h"
#include "develop/imageop_math.h"
#include "develop/develop.h"
#include "develop/tiling.h"
#include "develop/masks.h"
#include "gui/gtk.h"
#include "imageio/imageio_common.h"
#include "libs/colorpicker.h"
#include "libs/lib.h"
#include "libs/scopes.h"
#include "gui/color_picker_proxy.h"
#include "imageio/imageio_rawspeed.h" // for dt_rawspeed_crop_dcraw_filters

#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

// initial values for pipe->average_delay, these are in ms
#define DT_DEV_AVERAGE_DELAY_START 250
#define DT_DEV_PREVIEW_AVERAGE_DELAY_START 50

/*
  As this test is used in the early phase of a pixelpipe run we don't want to shutdown
  the pipe for changed data or zoom.
*/
static inline gboolean _pipe_has_shutdown(dt_dev_pixelpipe_t *pipe)
{
  const dt_dev_pixelpipe_stopper_t stopper = dt_atomic_get_int(&pipe->shutdown);
  return stopper > DT_DEV_PIXELPIPE_PROCESSING
      && stopper != DT_DEV_PIXELPIPE_STOP_ZOOM
      && stopper != DT_DEV_PIXELPIPE_STOP_DATA;
}

// benchmarking and pfm dumps should happen for these pipes if there is no shutdown request
static inline gboolean _is_debug_pipe(dt_dev_pixelpipe_t *pipe)
{
  return (dt_pipe_is_full(pipe) || dt_pipe_is_export(pipe))
      && (dt_atomic_get_int(&pipe->shutdown) == DT_DEV_PIXELPIPE_PROCESSING);
}

// forward declarations for mask cache helpers
static void _clear_piece_mask_caches(dt_dev_pixelpipe_iop_t *piece);
static void _free_distort_bufs(dt_dev_pixelpipe_t *pipe);

static void _discard_rasters(dt_dev_pixelpipe_iop_t *piece)
{
  piece->pipe->mask_cache_size -= piece->raster_bytes;
  piece->raster_bytes = 0;
  piece->raster_hash = DT_INVALID_HASH;
  g_hash_table_remove_all(piece->raster_masks);
}

#include "develop/pixelpipe_cache.c"

const char *dt_dev_pixelpipe_type_to_str(const dt_dev_pixelpipe_type_t pipe_type)
{
  const gboolean fast = pipe_type & DT_DEV_PIXELPIPE_FAST;
  const gboolean dev = pipe_type & DT_DEV_PIXELPIPE_IMAGE;

#define PT_STR(name) fast ? dev ? #name "/fast/dev" \
                                : #name "/fast"     \
                          : dev ? #name "/dev"      \
                                : #name

  switch(pipe_type & DT_DEV_PIXELPIPE_ANY)
  {
    case DT_DEV_PIXELPIPE_PREVIEW:   return PT_STR(preview);
    case DT_DEV_PIXELPIPE_PREVIEW2:  return PT_STR(preview2);
    case DT_DEV_PIXELPIPE_FULL:      return PT_STR(full);
    case DT_DEV_PIXELPIPE_THUMBNAIL: return PT_STR(thumbnail);
    case DT_DEV_PIXELPIPE_EXPORT:    return PT_STR(export);
    default:                         return PT_STR(unknown);
  }

#undef PT_STR
}

const char *dt_dev_pixelpipe_shutdown_to_str(const dt_dev_pixelpipe_stopper_t stopper)
{
  switch(stopper)
  {
  case DT_DEV_PIXELPIPE_STOP_NO:    return "DT_DEV_PIXELPIPE_STOP_NO";
  case DT_DEV_PIXELPIPE_PROCESSING: return "DT_DEV_PIXELPIPE_PROCESSING";
  case DT_DEV_PIXELPIPE_STOP_NODES: return "DT_DEV_PIXELPIPE_STOP_NODES";
  case DT_DEV_PIXELPIPE_STOP_HQ:    return "DT_DEV_PIXELPIPE_STOP_HQ";
  case DT_DEV_PIXELPIPE_STOP_ZOOM:  return "DT_DEV_PIXELPIPE_STOP_ZOOM";
  case DT_DEV_PIXELPIPE_STOP_DATA:  return "DT_DEV_PIXELPIPE_STOP_DATA";
  case DT_DEV_PIXELPIPE_STOP_PIECE: return "DT_DEV_PIXELPIPE_STOP_PIECE";
  default:                          return "DT_DEV_PIXELPIPE_STOP_UNDEFINED";
  }
}

void dt_print_pipe_ext(const char *title,
                       const dt_dev_pixelpipe_t *pipe,
                       const dt_iop_module_t *module,
                       const int device,
                       const dt_iop_roi_t *roi_in,
                       const dt_iop_roi_t *roi_out,
                       const char *msg, ...)
{
  char vtit[128];
  char vmod[128];
  char order[64] = { 0 };
  char dev[32] = { 0 };
  char vbuf[1024] = { 0 };
  char roi[128] = { 0 };
  char roo[128] = { 0 };
  char pname[32] = { 0 };
  char masking[64] = { 0 };
  char area[32];
  char shift[32];

  snprintf(vtit, sizeof(vtit), "%s", title);

  if(module)
  {
    if(module->iop_order == INT_MAX)
      snprintf(order, sizeof(order), "MAX");
    else if(module->iop_order < INT_MAX && module->iop_order >= 0)
      snprintf(order, sizeof(order), "%i", module->iop_order);
    else
      snprintf(order, sizeof(order), "NEG %i", module->iop_order);
  }

  snprintf(vmod, sizeof(vmod), "%s%s",
    module ? module->op : "",
    module ? dt_iop_get_instance_id(module) : "");

  if(device == DT_DEVICE_CPU)
    snprintf(dev, sizeof(dev), "CPU");
  else if(device > DT_DEVICE_CPU)
    snprintf(dev, sizeof(dev), "CL%i", device);
  else if(device != DT_DEVICE_NONE)
    snprintf(dev, sizeof(dev), "??? %i", device);

  const gboolean identical = roi_in && roi_out && (memcmp(roi_in, roi_out, sizeof(dt_iop_roi_t)) == 0);
  const gboolean show_roo = roi_out && !identical;

  if(roi_in)
  {
    snprintf(shift, sizeof(shift), "(%i/%i)", roi_in->x, roi_in->y);
    snprintf(area, sizeof(area), "%ix%i", roi_in->width, roi_in->height);
    snprintf(roi, sizeof(roi), "%11s %10s sc=%.4f%s", shift, area, roi_in->scale, show_roo ? "" : identical ? " same;" : " none;");
  }

  if(show_roo)
  {
    snprintf(shift, sizeof(shift), "(%i/%i)", roi_out->x, roi_out->y);
    snprintf(area, sizeof(area), "%ix%i", roi_out->width, roi_out->height);
    snprintf(roo, sizeof(roo), "%s --> %11s %10s sc=%.4f;", roi_in ? "" : "none", shift, area, roi_out->scale);
  }

  if(pipe)
  {
    snprintf(pname, sizeof(pname), "[%s%s%s]",
      pipe->tiling ? "T" : "",
      dt_dev_pixelpipe_type_to_str(pipe->type),
      dt_pipe_is_canvas(pipe) && pipe->view.late_scaling ? " HQ" : "");
    if(pipe->mask_display == DT_DEV_PIXELPIPE_DISPLAY_PASSTHRU)
      snprintf(masking, sizeof(masking), " passthru");
    else if(pipe->mask_display & DT_DEV_PIXELPIPE_DISPLAY_ANY)
      snprintf(masking, sizeof(masking),
               " masking=%#x %s%s", pipe->mask_display,
               pipe->bypass_blendif ? ", bypass blend" : "",
               pipe->mask_display & DT_DEV_PIXELPIPE_DISPLAY_STICKY ? ", sticky" : "");
  }

  va_list ap;
  va_start(ap, msg);
  vsnprintf(vbuf, sizeof(vbuf), msg, ap);
  va_end(ap);

  dt_print_ext("%-25s %-3s %-16s %-22s %4s %s%s%s%s",
               vtit, dev, pname, vmod, order, roi, roo, masking, vbuf);
}

static gboolean _dev_pixelpipe_init_cached(dt_dev_pixelpipe_t *pipe,
                                           const size_t size,
                                           const int32_t entries,
                                           const int32_t fraction,
                                           const uint32_t delay);
gboolean dt_dev_pixelpipe_init_export(dt_dev_pixelpipe_t *pipe,
                                      const int32_t width,
                                      const int32_t height,
                                      const int levels,
                                      const gboolean store_masks)
{
  const gboolean res =
    _dev_pixelpipe_init_cached(pipe, sizeof(float) * 4 * width * height, DT_PIPECACHE_MIN, 0, 1);
  pipe->type = DT_DEV_PIXELPIPE_EXPORT;
  pipe->levels = levels;
  pipe->store_all_raster_masks = store_masks;
  return res;
}

gboolean dt_dev_pixelpipe_init_thumbnail(dt_dev_pixelpipe_t *pipe,
                                         const int32_t width,
                                         const int32_t height)
{
  const gboolean res =
    _dev_pixelpipe_init_cached(pipe, sizeof(float) * 4 * width * height, DT_PIPECACHE_MIN, 0, 1);
  pipe->type = DT_DEV_PIXELPIPE_THUMBNAIL;
  return res;
}

gboolean dt_dev_pixelpipe_init_dummy(dt_dev_pixelpipe_t *pipe,
                                     const int32_t width,
                                     const int32_t height)
{
  const gboolean res =
    _dev_pixelpipe_init_cached(pipe, sizeof(float) * 4 * width * height, 0, 0, DT_DEV_AVERAGE_DELAY_START);
  pipe->type = DT_DEV_PIXELPIPE_THUMBNAIL;
  return res;
}

static gboolean _init_screen_pipe(dt_dev_pixelpipe_t *pipe, const dt_dev_pixelpipe_type_t type,
                                 const int fraction, const uint32_t delay)
{
  const int entries = DT_PIPECACHE_MIN + (darktable.pipe_cache ? 2 : 0);
  const gboolean res = _dev_pixelpipe_init_cached(pipe, 0, entries, fraction, delay);
  pipe->type = type;
  return res;
}

gboolean dt_dev_pixelpipe_init_preview(dt_dev_pixelpipe_t *pipe)
{
  return _init_screen_pipe(pipe, DT_DEV_PIXELPIPE_PREVIEW, 32, DT_DEV_PREVIEW_AVERAGE_DELAY_START);
}

gboolean dt_dev_pixelpipe_init_preview2(dt_dev_pixelpipe_t *pipe)
{
  return _init_screen_pipe(pipe, DT_DEV_PIXELPIPE_PREVIEW2, 32, DT_DEV_AVERAGE_DELAY_START);
}

gboolean dt_dev_pixelpipe_init(dt_dev_pixelpipe_t *pipe)
{
  return _init_screen_pipe(pipe, DT_DEV_PIXELPIPE_FULL, 8, DT_DEV_AVERAGE_DELAY_START);
}

static gboolean _dev_pixelpipe_init_cached(dt_dev_pixelpipe_t *pipe,
                                           const size_t size,
                                           const int32_t entries,
                                           const int32_t fraction,
                                           const uint32_t delay)
{
  pipe->devid = DT_DEVICE_CPU;
  pipe->loading = FALSE;
  pipe->input_changed = FALSE;
  pipe->changed = DT_DEV_PIPE_UNCHANGED;
  dt_pipe_request(pipe);
  pipe->processed_width = pipe->backbuf_width = pipe->iwidth = pipe->final_width = 0;
  pipe->processed_height = pipe->backbuf_height = pipe->iheight = pipe->final_height = 0;
  pipe->nodes = NULL;
  pipe->backbuf = NULL;
  pipe->frame = NULL;
  pipe->measurements = NULL;
  pipe->observations = NULL;
  pipe->output_imgid = NO_IMGID;

  memset(&pipe->scharr, 0, sizeof(dt_dev_detail_mask_t));
  pipe->want_detail_mask = FALSE;
  pipe->detail_source = NULL;

  dt_atomic_set_int(&pipe->shutdown, DT_DEV_PIXELPIPE_STOP_NO);
  pipe->opencl_error = FALSE;
  pipe->tiling = FALSE;
  pipe->requested_view = pipe->view = (dt_dev_pixelpipe_view_t){ 0 };
  pipe->mask_display = DT_DEV_PIXELPIPE_DISPLAY_NONE;
  pipe->mask_display_empty = FALSE;
  pipe->bypass_blendif = FALSE;
  pipe->average_delay = 1000 * delay;
  pipe->levels = IMAGEIO_RGB | IMAGEIO_INT8;
  dt_pthread_mutex_init(&pipe->mutex);
  dt_pthread_mutex_init(&pipe->backbuf_mutex);
  dt_pthread_mutex_init(&pipe->busy_mutex);
  pipe->delivery = (dt_color_delivery_t){ 0 };
  pipe->resolved_proof = (dt_color_proof_t){ 0 };
  pipe->proof = (dt_proof_settings_t){ 0 };
  memset(&pipe->icc, 0, sizeof(pipe->icc));
  pipe->icc.type = DT_COLORSPACE_NONE;
  pipe->icc.intent = DT_INTENT_LAST;
  pipe->colorout_order = INT_MAX;
  pipe->forms = NULL;
  pipe->edit = NULL;
  pipe->store_all_raster_masks = FALSE;
  pipe->work_profile_info = NULL;
  pipe->input_profile_info = NULL;
  pipe->output_profile_info = NULL;
  pipe->export_profile_info = NULL;
  pipe->output_headroom = 1.0f;
  memset(&pipe->output, 0, sizeof(pipe->output));
  pipe->output.image.type = DT_COLORSPACE_NONE;
  pipe->output.image.headroom = 1.0f;
  pipe->output.device.type = DT_COLORSPACE_NONE;
  pipe->output.device.headroom = 1.0f;
  pipe->window = DT_COLORSPACE_NONE;
  memset(&pipe->colorout_encoding, 0, sizeof(pipe->colorout_encoding));
  pipe->colorout_encoding.type = DT_COLORSPACE_NONE;
  pipe->colorout_request = DT_INITHASH;
  pipe->output_clip = FALSE;
  memset(&pipe->output_encoding, 0, sizeof(pipe->output_encoding));
  pipe->output_encoding.type = DT_COLORSPACE_NONE;
  pipe->plan_complete = FALSE;
  pipe->runs = 0;
  pipe->bcache_data = NULL;
  pipe->bcache_size = 0;
  pipe->bcache_hash = DT_INVALID_HASH;
  memset(pipe->mask_distort_buf, 0, sizeof(pipe->mask_distort_buf));
  memset(pipe->mask_distort_buf_size, 0, sizeof(pipe->mask_distort_buf_size));
  pipe->mask_cache_size = 0;
  dt_dev_wb_set_neutral(&pipe->wb);
  return dt_dev_pixelpipe_cache_init(pipe, entries, size, fraction);
}

static inline size_t _dev_used_cachemem(void)
{
  const dt_develop_t *dev = darktable.develop;
  return  _get_pipe_cache_mem(dev->full.pipe)
        + _get_pipe_cache_mem(dev->preview2.pipe)
        + _get_pipe_cache_mem(dev->preview_pipe);
}

size_t dt_get_available_pipe_mem(const dt_dev_pixelpipe_t *pipe)
{
  const size_t cachemem = _dev_used_cachemem();
  const size_t allmem = dt_get_available_mem();
  const size_t safemem = allmem > cachemem ? allmem - cachemem : 0;
  const size_t granted = MAX(safemem, DT_MEGA * 128);

  const gboolean warn = (cachemem > allmem / 2) || (granted < DT_MEGA * 1024);
  if(warn)
    dt_print_pipe(DT_DEBUG_PIPE | DT_DEBUG_TILING, "pipemem warning",
      pipe, NULL, DT_DEVICE_NONE, NULL, NULL,
      "allmem=%zuMB, cachemem=%zuMB, granted=%zuMB",
      allmem / DT_MEGA, cachemem / DT_MEGA, granted / DT_MEGA);

  return granted / (dt_pipe_is_thumb(pipe) ? 3 : 1);
}

static void _source_format(const dt_dev_pixelpipe_t *pipe, dt_iop_buffer_dsc_t *dsc)
{
  *dsc = pipe->image.buf_dsc;

  if(!(dt_image_is_raw(&pipe->image)))
  {
    // image max is normalized before
    for(int k = 0; k < 4; k++) dsc->processed_maximum[k] = 1.0f;
  }
}

static void _piece_input_grid(dt_dev_pixelpipe_iop_t *piece)
{
  piece->iwidth = piece->pipe->iwidth;
  piece->iheight = piece->pipe->iheight;
  piece->iscale = piece->pipe->iscale;
}

// the same image and ROI can address different source rows. Hash the
// normalized descriptor fields individually to exclude alignment padding
static dt_hash_t _source_key(const dt_dev_pixelpipe_t *pipe)
{
  const dt_iop_buffer_dsc_t *const d = &pipe->dsc;
  dt_hash_t hash = dt_hash(DT_INITHASH, &pipe->image.id, sizeof(pipe->image.id));
  hash = dt_hash(hash, &pipe->iwidth, sizeof(pipe->iwidth));
  hash = dt_hash(hash, &pipe->iheight, sizeof(pipe->iheight));
  hash = dt_hash(hash, &pipe->iscale, sizeof(pipe->iscale));
  hash = dt_hash(hash, &d->channels, sizeof(d->channels));
  hash = dt_hash(hash, &d->datatype, sizeof(d->datatype));
  hash = dt_hash(hash, &d->filters, sizeof(d->filters));
  if(d->filters == 9) hash = dt_hash(hash, d->xtrans, sizeof(d->xtrans));
  hash = dt_hash(hash, &d->rawprepare, sizeof(d->rawprepare));
  hash = dt_hash(hash, &d->temperature.enabled, sizeof(d->temperature.enabled));
  hash = dt_hash(hash, d->temperature.coeffs, sizeof(d->temperature.coeffs));
  hash = dt_hash(hash, d->processed_maximum, sizeof(d->processed_maximum));
  return dt_hash(hash, &d->cst, sizeof(d->cst));
}

void dt_dev_pixelpipe_set_input(dt_dev_pixelpipe_t *pipe,
                                dt_develop_t *dev,
                                float *input,
                                const int width,
                                const int height,
                                const float iscale)
{
  if(pipe->iwidth != width || pipe->iheight != height || pipe->iscale != iscale)
  {
    pipe->iwidth = width;
    pipe->iheight = height;
    pipe->iscale = iscale;
    for(GList *n = pipe->nodes; n; n = n->next)
      _piece_input_grid(n->data);
  }
  pipe->input = input;
  dt_pthread_mutex_lock(&dev->history_mutex);
  pipe->image = dev->image_storage;
  dt_pthread_mutex_unlock(&dev->history_mutex);
  _source_format(pipe, &pipe->dsc);
}

void dt_dev_pixelpipe_set_icc(dt_dev_pixelpipe_t *pipe,
                              const dt_color_target_t *override)
{
  pipe->icc = *override;
}

// the job mutex admits one writer per pipe. Only that writer can enter
// RUNNING, so a request during rendering must win over its completion
gboolean dt_pipe_accept(dt_dev_pixelpipe_t *pipe)
{
  return g_atomic_int_compare_and_exchange(&pipe->status, DT_DEV_PIXELPIPE_RUNNING,
                                          DT_DEV_PIXELPIPE_VALID);
}

void dt_dev_pixelpipe_set_shutdown(dt_dev_pixelpipe_t *pipe,
                                   const dt_dev_pixelpipe_stopper_t stopper)
{
  int expected = DT_DEV_PIXELPIPE_PROCESSING;
  const gboolean new = dt_atomic_CAS_int(&pipe->shutdown, &expected, stopper);
  if(new)
    dt_print_pipe(DT_DEBUG_PIPE, "pipe shutdown request",
      pipe, NULL, pipe->devid, NULL, NULL,
      "%s", dt_dev_pixelpipe_shutdown_to_str(stopper));
  else
    dt_print_pipe(DT_DEBUG_PIPE | DT_DEBUG_VERBOSE, "pipe shutdown request",
      pipe, NULL, pipe->devid, NULL, NULL,
      "to %s %s. was %s",
      dt_dev_pixelpipe_shutdown_to_str(stopper),
      expected == DT_DEV_PIXELPIPE_STOP_NO ? "ignored" : "failed",
      dt_dev_pixelpipe_shutdown_to_str(expected));
}

static void _release_measurements(struct dt_dev_measurements_t *request);
static void _discard_observations(struct dt_dev_observations_t *obs);

void dt_dev_pixelpipe_cleanup(dt_dev_pixelpipe_t *pipe)
{
  dt_dev_pixelpipe_cleanup_nodes(pipe);
  dt_pthread_mutex_lock(&pipe->backbuf_mutex);
  // so now it's safe to clean up cache:
  dt_dev_pixelpipe_cache_cleanup(pipe);
  _free_distort_bufs(pipe);

  _release_measurements(pipe->measurements);
  _discard_observations(pipe->observations);
  dt_frame_unref(pipe->frame);
  pipe->frame = NULL;
  pipe->backbuf = NULL;
  pipe->backbuf_width = 0;
  pipe->backbuf_height = 0;

  dt_pthread_mutex_unlock(&pipe->backbuf_mutex);
  dt_pthread_mutex_destroy(&pipe->backbuf_mutex);

  pipe->output_imgid = NO_IMGID;

  dt_pthread_mutex_destroy(&pipe->busy_mutex);
  dt_pthread_mutex_destroy(&pipe->mutex);
}

static void _clear_plan(dt_dev_pixelpipe_plan_t *plan)
{
  g_slist_free(plan->raster_ids);
  g_clear_pointer(&plan->info, g_bytes_unref);
}

void dt_dev_pixelpipe_cleanup_nodes(dt_dev_pixelpipe_t *pipe)
{
  // tell pipe that it should shut itself down if currently running
  dt_dev_pixelpipe_set_shutdown(pipe, DT_DEV_PIXELPIPE_STOP_NODES);

  // FIXME: either this or all process() -> gdk mutices have to be changed!
  //        (this is a circular dependency on busy_mutex and the gdk mutex)
  // [[does the above still apply?]]
  dt_pthread_mutex_lock(&pipe->busy_mutex); // block until the pipe has shut down

  // destroy all nodes
  for(GList *nodes = pipe->nodes; nodes; nodes = g_list_next(nodes))
  {
    dt_dev_pixelpipe_iop_t *piece = nodes->data;
    // printf("cleanup module `%s'\n", piece->module->name());
    piece->module->cleanup_pipe(piece->module, pipe, piece);
    free(piece->blendop_data);
    piece->blendop_data = NULL;
    dt_free_align(piece->histogram);
    piece->histogram = NULL;
    _clear_plan(&piece->plan);
    g_clear_pointer(&piece->readout, dt_dev_readout_free);
    _discard_rasters(piece);
    g_hash_table_destroy(piece->raster_masks);
    piece->raster_masks = NULL;
    _clear_piece_mask_caches(piece);
    dt_masks_refine_bypass_cleanup(&piece->refine_bypass);
    free(piece);
  }
  g_list_free(pipe->nodes);
  pipe->nodes = NULL;

  dt_dev_clear_scharr_mask(pipe);
  pipe->want_detail_mask = FALSE;
  pipe->detail_source = NULL;

  g_list_free_full(pipe->forms, (GDestroyNotify)dt_masks_free_form);
  pipe->forms = NULL;
  pipe->edit = NULL;

  dt_pthread_mutex_unlock(&pipe->busy_mutex);	// safe for others to mess with the pipe now
}

void dt_dev_pixelpipe_rebuild(dt_develop_t *dev)
{
  dev->full.pipe->changed |= DT_DEV_PIPE_REMOVE;
  dev->preview_pipe->changed |= DT_DEV_PIPE_REMOVE;
  dev->preview2.pipe->changed |= DT_DEV_PIPE_REMOVE;

  dt_dev_pixelpipe_cache_request(dev->full.pipe, 0);
  dt_dev_pixelpipe_cache_request(dev->preview_pipe, 0);
  dt_dev_pixelpipe_cache_request(dev->preview2.pipe, 0);

  // invalidate buffers and force redraw of darkroom
  dt_dev_invalidate_all(dev);
}

void dt_dev_pixelpipe_create_nodes(dt_dev_pixelpipe_t *pipe,
                                   dt_develop_t *dev)
{
  dt_pthread_mutex_lock(&pipe->busy_mutex); // block until pipe is idle
  // clear any pending shutdown request
  dt_atomic_set_int(&pipe->shutdown, DT_DEV_PIXELPIPE_STOP_NO);
  // check that the pipe was actually properly cleaned up after the last run
  g_assert(pipe->nodes == NULL);
  pipe->colorout_order = INT_MAX;
  for(const GList *n = dev->edits; n; n = n->next)
  {
    const dt_dev_module_edit_t *const edit = n->data;
    dt_iop_module_t *const module = edit->module;
    dt_dev_pixelpipe_iop_t *piece = calloc(1, sizeof(dt_dev_pixelpipe_iop_t));
    piece->iop_order = edit->iop_order;
    piece->multi_priority = edit->multi_priority;
    if(dt_iop_module_is(module, "colorout")) pipe->colorout_order = piece->iop_order;
    piece->enabled = edit->enabled;
    piece->histogram_cst = IOP_CS_NONE;
    piece->histogram_bins = 256;
    piece->colors = module->default_colorspace(module, pipe, NULL) == IOP_CS_RAW ? 1 : 4;
    piece->module = module;
    piece->pipe = pipe;
    _piece_input_grid(piece);
    piece->hash = DT_INVALID_HASH;
    piece->raster_masks = g_hash_table_new_full(g_direct_hash,
                                                g_direct_equal, NULL, dt_free_align_ptr);
    dt_iop_init_pipe(piece->module, pipe, piece);
    pipe->nodes = g_list_append(pipe->nodes, piece);
  }
  dt_pthread_mutex_unlock(&pipe->busy_mutex);
}

// a preset or style can ask for an operation incompatible with this source
static gboolean _edit_enabled(const dt_dev_pixelpipe_t *pipe,
                              const dt_develop_t *dev,
                              const dt_dev_module_edit_t *edit)
{
  dt_iop_module_t *const module = edit->module;
  const gboolean raw = dt_image_is_rawprepare_supported(&pipe->image);
  gboolean enabled = edit->enabled;
  if(dt_iop_module_is(module, "demosaic") || dt_iop_module_is(module, "rawprepare"))
    enabled = edit->default_enabled;
  else if(!raw && (dt_iop_module_is(module, "rawdenoise")
                   || dt_iop_module_is(module, "hotpixels")
                   || dt_iop_module_is(module, "cacorrect")))
    enabled = FALSE;

  if(enabled != edit->enabled)
  {
    if(enabled)
      dt_iop_set_module_trouble_message(module,
         _("enabled as required"),
         _("history had module disabled but it is required for"
           " this type of image.\nlikely introduced by applying a preset,"
           " style or history copy&paste"),
         NULL);
    else
      dt_iop_set_module_trouble_message(module,
         _("disabled as not appropriate"),
         _("history had module enabled but it is not allowed for this type"
           " of image.\nlikely introduced by applying a preset, style or"
           " history copy&paste"),
         NULL);
  }

  if(edit->iop_order == INT_MAX) return FALSE;
  for(const GList *m = dev->module_filter_out; m; m = m->next)
    if(dt_iop_module_is(module, m->data)) return FALSE;
  return enabled;
}

static gboolean _same_instances(const dt_dev_pixelpipe_t *pipe, const dt_develop_t *dev)
{
  const GList *node = pipe->nodes;
  const GList *instance = dev->edits;
  while(node && instance)
  {
    const dt_dev_pixelpipe_iop_t *const piece = node->data;
    const dt_dev_module_edit_t *const edit = instance->data;
    if(piece->module != edit->module || piece->iop_order != edit->iop_order
       || piece->multi_priority != edit->multi_priority)
      return FALSE;
    node = node->next;
    instance = instance->next;
  }
  return !node && !instance;
}

// the editor holds history_mutex across binding. Each pipe may have seen
// a different previous document, regardless of how undo groups the edits
static void _bind_document(dt_dev_pixelpipe_t *pipe, dt_develop_t *dev, const gboolean force)
{
  const gboolean rebuild = (pipe->changed & DT_DEV_PIPE_REMOVE) || !_same_instances(pipe, dev);
  if(rebuild)
  {
    dt_dev_pixelpipe_cleanup_nodes(pipe);
    dt_dev_pixelpipe_create_nodes(pipe, dev);
    dt_dev_pixelpipe_cache_request(pipe, 0);
  }

  dt_pthread_mutex_lock(&pipe->busy_mutex);
  if(pipe->view.focus != pipe->requested_view.focus)
    _free_blend_cache(pipe);
  pipe->view = pipe->requested_view;
  pipe->edit = NULL;
  g_list_free_full(pipe->forms, (GDestroyNotify)dt_masks_free_form);
  pipe->forms = dt_masks_dup_forms_deep(dev->forms, NULL);

  const gboolean all = force || rebuild || pipe->image.p_width != dev->image_storage.p_width
                       || pipe->image.p_height != dev->image_storage.p_height;
  pipe->image.p_width = dev->image_storage.p_width;
  pipe->image.p_height = dev->image_storage.p_height;
  if(all && (dt_pipe_is_full(pipe) || dt_pipe_is_preview(pipe)))
    pipe->proof = dt_colorspaces_proof_snapshot(darktable.color_profiles);

  _source_format(pipe, &pipe->dsc);
  const GList *instance = dev->edits;
  for(GList *n = pipe->nodes; n; n = n->next, instance = instance->next)
  {
    dt_dev_pixelpipe_iop_t *const piece = n->data;
    dt_iop_module_t *const module = piece->module;
    const dt_dev_module_edit_t *const edit = instance->data;
    if(module == dev->last_edit) pipe->edit = piece;
    if(!all && edit->revision == piece->edit_revision) continue;

    piece->enabled = _edit_enabled(pipe, dev, edit);
    piece->filtered = pipe->view.filter && pipe->view.filter_order < edit->iop_order
                      && (pipe->view.filter & module->operation_tags());
    // utility operations can enable themselves at commit
    dt_iop_commit_params(module, edit->params, edit->blend_params, pipe, piece);
    piece->edit_revision = edit->revision;
    dt_print_pipe(DT_DEBUG_PARAMS, "committed", pipe, module, DT_DEVICE_NONE, NULL, NULL,
                  "%s piece hash=%" PRIx64, piece->enabled ? "enabled" : "disabled", piece->hash);
  }
  dt_pthread_mutex_unlock(&pipe->busy_mutex);
}

void dt_dev_pixelpipe_synch_all(dt_dev_pixelpipe_t *pipe, dt_develop_t *dev)
{
  _bind_document(pipe, dev, TRUE);
}

void dt_dev_pixelpipe_synch_top(dt_dev_pixelpipe_t *pipe, dt_develop_t *dev)
{
  _bind_document(pipe, dev, FALSE);
}

void dt_dev_pixelpipe_change(dt_dev_pixelpipe_t *pipe, dt_develop_t *dev)
{
  dt_pthread_mutex_lock(&dev->history_mutex);
  if(pipe->changed & DT_DEV_PIPE_SYNCH)
    dt_dev_pixelpipe_synch_all(pipe, dev);
  else
    dt_dev_pixelpipe_synch_top(pipe, dev);
  pipe->changed = DT_DEV_PIPE_UNCHANGED;
  dt_pthread_mutex_unlock(&dev->history_mutex);

  dt_dev_pixelpipe_get_dimensions(pipe, dev, pipe->iwidth, pipe->iheight,
                                  &pipe->processed_width, &pipe->processed_height);
}

static void _dump_pipe_pfm_diff(const char *mod,
                                const void *indata,
                                const dt_iop_roi_t *roi_in,
                                const int inbpp,
                                const void *outdata,
                                const dt_iop_roi_t *roi_out,
                                const int outbpp,
                                const char *pipe)
{
  if(!darktable.dump_pfm_pipe) return;
  if(!mod) return;
  if(!dt_str_commasubstring(darktable.dump_pfm_pipe, mod)) return;
  if(inbpp != outbpp) return;
  if(!(inbpp == 16 || inbpp == 4)) return;


  const int fchannels = inbpp / 4;
  float *mixed = dt_alloc_align_float((size_t)fchannels * roi_out->width * roi_out->height);
  if(!mixed) return;

  const float *in = indata;
  const float *out = outdata;

  DT_OMP_FOR(collapse(2))
  for(int row = 0; row < roi_out->height; row++)
  {
    for(int col = 0; col < roi_out->width; col++)
    {
      const size_t ox = fchannels * (row * roi_out->width + col);
      const int irow = row + roi_out->y;
      const int icol = col + roi_out->x;

      for(int c = 0; c < fchannels; c++)
      {
        if((irow < roi_in->height)
           && (icol < roi_in->width)
           && (icol >= 0)
           && (irow >= 0))
        {
          mixed[ox+c] = fabsf(in[fchannels * (irow * roi_in->width + icol)+c] - out[ox+c]);
        }
        else
          mixed[ox+c] = 0.0f;
      }
    }
  }
  dt_dump_pfm_file(pipe, mixed, roi_out->width, roi_out->height,
                   outbpp, mod, "[dt_dump_pipe_pfm]", TRUE, TRUE, TRUE);
  dt_free_align(mixed);
}

#ifdef HAVE_OPENCL
// helper for copy image to host with local error message
static int _copy_image_to_host_err(const int devid,
                                   void *host,
                                   cl_mem img,
                                   const int wd,
                                   const int ht,
                                   const int bpp,
                                   const char *msg)
{
  const size_t reg[2] = { wd, ht };
  const int err = dt_opencl_read_host_from_image_raw(devid, host, img, CLIMG_ORIGIN, reg, (size_t)wd * bpp, TRUE);
  if(err != CL_SUCCESS)
    dt_print(DT_DEBUG_ALWAYS, "[dt_opencl_copy_image_to_host '%s'] devid=%d %dx%d bpp=%d failed: '%s'",
      msg, devid, wd, ht, bpp, cl_errstr(err));
  return err;
}
#endif

static dt_hash_t _histogram_key(dt_dev_pixelpipe_iop_t *piece)
{
  dt_hash_t key = dt_dev_pixelpipe_piece_hash(piece, &piece->processed_roi_in, FALSE);
  const dt_iop_colorspace_type_t input = piece->plan.input_cst;
  key = dt_hash(key, &input, sizeof(input));
  key = dt_hash(key, &piece->histogram_bins, sizeof(piece->histogram_bins));
  key = dt_hash(key, &piece->histogram_cst, sizeof(piece->histogram_cst));
  return dt_hash(key, &piece->histogram_middle_grey, sizeof(piece->histogram_middle_grey));
}

static gboolean _collect_histogram(dt_dev_pixelpipe_iop_t *piece,
                               const void *input,
                               const dt_iop_roi_t *roi,
                               int *histogram_device,
                               const int devid,
                               float *buffer,
                               const size_t bufsize)
{
  if(!piece->plan.preview_histogram && piece->histogram_domain != DT_DEV_HISTOGRAM_PROCESS) return TRUE;
  const dt_hash_t key = _histogram_key(piece);
  if(key != DT_INVALID_HASH && piece->histogram_hash == key && !piece->pipe->nocache) return TRUE;
  piece->histogram_hash = DT_INVALID_HASH;

  const dt_histogram_roi_t full = { .width = roi->width, .height = roi->height };
  dt_dev_histogram_collection_params_t params = { .roi = &full, .bins_count = piece->histogram_bins };
  const dt_iop_colorspace_type_t cst = piece->plan.input_cst;
  const dt_iop_order_iccprofile_info_t *const profile = dt_ioppr_get_pipe_work_profile_info(piece->pipe);
  uint32_t **const bins = &piece->histogram;
  uint32_t *const maximum = piece->histogram_max;

  float *tmp = NULL;
#ifdef HAVE_OPENCL
  if(devid > DT_DEVICE_CPU)
  {
    if(dt_histogram_helper_cl(devid, &params, &piece->histogram_stats, cst, piece->histogram_cst,
                              (cl_mem)input, bins, maximum, piece->histogram_middle_grey, profile))
    {
      piece->histogram_hash = key;
      *histogram_device = devid;
      return TRUE;
    }

    // the host output is still empty and can hold a device readback
    const size_t bytes = (size_t)roi->width * roi->height * 4 * sizeof(float);
    if(bufsize < bytes) buffer = tmp = dt_alloc_aligned(bytes);
    if(!buffer || _copy_image_to_host_err(devid, buffer, (cl_mem)input, roi->width, roi->height,
                                          4 * sizeof(float), "histogram collection") != CL_SUCCESS)
    {
      dt_free_align(tmp);
      return FALSE;
    }
    input = buffer;
  }
#endif
  dt_histogram_helper(&params, &piece->histogram_stats, cst, piece->histogram_cst,
                      input, bins, maximum, piece->histogram_middle_grey, profile);
  dt_free_align(tmp);
  if(!*bins) return FALSE;
  piece->histogram_hash = key;
  *histogram_device = DT_DEVICE_CPU;
  return TRUE;
}

typedef struct dt_module_histogram_t
{
  dt_iop_module_t *module;
  dt_dev_histogram_stats_t stats;
  uint32_t maximum[4];
  uint32_t *bins;
} dt_module_histogram_t;

typedef struct dt_dev_measurements_t
{
  dt_atomic_int refs;
  const dt_iop_color_picker_t *picker; // identity only
  dt_iop_module_t *module;
  dt_iop_colorspace_type_t cst;
  gboolean restricted;
  dt_scope_request_t scope;
  GSList *queries;
  unsigned int count;
  dt_picker_selection_t samples[];
} dt_dev_measurements_t;

typedef struct dt_dev_observations_t
{
  dt_dev_measurements_t *request;
  GSList *histograms;
  GSList *results;
  GHashTable *answers;
  dt_picker_result_t *colors;
  dt_scope_result_t scope;
  lib_colorpicker_stats input, output;
  gboolean picked;
} dt_dev_observations_t;

static void _release_measurements(dt_dev_measurements_t *request)
{
  if(!request || dt_atomic_sub_int(&request->refs, 1) != 1) return;
  g_clear_pointer(&request->scope.background, g_bytes_unref);
  g_slist_free_full(request->queries, (GDestroyNotify)g_bytes_unref);
  g_free(request);
}

static dt_picker_selection_t _selection(const dt_colorpicker_sample_t *sample)
{
  dt_picker_selection_t selection = {
    .id = sample->id, .size = sample->size, .denoise = sample->denoise, .pick_output = sample->pick_output
  };
  if(sample->size == DT_LIB_COLORPICKER_SIZE_POINT)
    memcpy(selection.coordinates, sample->point, sizeof(sample->point));
  else
    memcpy(selection.coordinates, sample->box, sizeof(sample->box));
  return selection;
}

static gboolean _restricted(const dt_iop_color_picker_t *picker)
{
  return picker && !picker->module && darktable.lib->proxy.colorpicker.restrict_histogram;
}

// GTK owns the list and widgets. A restart can reuse this request even
// after a sample has been removed or a new job has been queued
void dt_dev_pixelpipe_capture_observations(dt_develop_t *dev)
{
  GSList *const live = darktable.lib->proxy.colorpicker.live_samples;
  const unsigned int capacity = 1 + g_slist_length(live);
  dt_dev_measurements_t *const request =
    g_malloc0(sizeof(*request) + capacity * sizeof(dt_picker_selection_t));
  dt_atomic_set_int(&request->refs, 1);
  for(const GList *n = g_list_last(dev->iop); n; n = n->prev)
  {
    const dt_iop_module_t *const m = n->data;
    if(m->preview_measurement)
      request->queries = g_slist_prepend(request->queries, g_bytes_ref(m->preview_measurement));
  }
  if(dt_iop_color_picker_is_visible(dev))
  {
    request->picker = darktable.lib->proxy.colorpicker.picker_proxy;
    request->module = request->picker->module;
    request->cst = dt_iop_color_picker_get_active_cst(request->module);
    request->restricted = _restricted(request->picker);
    request->samples[request->count++] = _selection(darktable.lib->proxy.colorpicker.primary_sample);
  }
  for(const GSList *l = live; l; l = l->next)
  {
    const dt_colorpicker_sample_t *const sample = l->data;
    if(!sample->locked) request->samples[request->count++] = _selection(sample);
  }

  darktable.lib->proxy.histogram.capture(darktable.lib->proxy.histogram.module, &request->scope);
  dt_dev_pixelpipe_t *const pipe = dev->preview_pipe;
  dt_pthread_mutex_lock(&pipe->backbuf_mutex);
  dt_dev_measurements_t *const previous = pipe->measurements;
  pipe->measurements = request;
  dt_pthread_mutex_unlock(&pipe->backbuf_mutex);
  _release_measurements(previous);
}

static dt_dev_measurements_t *_get_measurements(dt_dev_pixelpipe_t *pipe)
{
  dt_pthread_mutex_lock(&pipe->backbuf_mutex);
  dt_dev_measurements_t *const request = pipe->measurements;
  dt_atomic_incr_int(&request->refs);
  dt_pthread_mutex_unlock(&pipe->backbuf_mutex);
  return request;
}

static dt_dev_observations_t *_begin_observations(dt_dev_measurements_t *request)
{
  if(!request) return NULL;
  dt_dev_observations_t *const obs = dt_calloc1_align_type(dt_dev_observations_t);
  obs->request = request;
  if(request->queries)
    obs->answers = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, (GDestroyNotify)g_bytes_unref);
  dt_atomic_incr_int(&request->refs);
  if(obs->request->count)
    obs->colors = dt_calloc_align_type(dt_picker_result_t, obs->request->count);
  return obs;
}

static void _free_histogram(gpointer data)
{
  dt_module_histogram_t *const h = data;
  free(h->bins);
  g_free(h);
}

static void _discard_observations(dt_dev_observations_t *obs)
{
  if(!obs) return;
  _release_measurements(obs->request);
  dt_free_align(obs->colors);
  dt_scope_result_clear(&obs->scope);
  g_slist_free_full(obs->histograms, _free_histogram);
  g_slist_free_full(obs->results, dt_dev_readout_free);
  g_clear_pointer(&obs->answers, g_hash_table_destroy);
  dt_free_align(obs);
}

// a piece keeps its working histogram (automatic levels reads it). The
// module's copy is read by GTK and must stay intact until a frame commits
static void _save_histogram(dt_dev_observations_t *obs, const dt_dev_pixelpipe_iop_t *piece)
{
  const size_t size = piece->histogram_stats.buf_size;
  dt_module_histogram_t *const h = g_new(dt_module_histogram_t, 1);
  h->module = piece->module;
  h->stats = piece->histogram_stats;
  memcpy(h->maximum, piece->histogram_max, sizeof(h->maximum));
  h->bins = malloc(size);
  if(!h->bins)
  {
    g_free(h);
    return;
  }
  memcpy(h->bins, piece->histogram, size);
  obs->histograms = g_slist_prepend(obs->histograms, h);
}

static gboolean _same_selection(const dt_picker_selection_t *selection,
                                const dt_colorpicker_sample_t *sample)
{
  const dt_picker_selection_t current = _selection(sample);
  return current.id == selection->id && current.size == selection->size
    && current.denoise == selection->denoise && current.pick_output == selection->pick_output
    && !memcmp(current.coordinates, selection->coordinates, sizeof(current.coordinates));
}

static gboolean _apply_samples(dt_dev_observations_t *obs, dt_develop_t *dev)
{
  const dt_dev_measurements_t *const request = obs->request;
  const dt_iop_color_picker_t *const picker = dt_iop_color_picker_is_visible(dev)
    ? darktable.lib->proxy.colorpicker.picker_proxy : NULL;
  dt_colorpicker_sample_t *const primary = darktable.lib->proxy.colorpicker.primary_sample;
  const gboolean match = picker && picker == request->picker && picker->module == request->module
    && picker->picker_cst == request->cst && _same_selection(request->samples, primary);
  if(match && obs->colors[0].scope_profile) primary->result = obs->colors[0];

  // live samples are appended in id order. Removal, locking and address
  // reuse must never redirect an earlier measurement to another sample
  gboolean refresh = picker && !match;
  unsigned int i = request->picker ? 1 : 0;
  for(const GSList *l = darktable.lib->proxy.colorpicker.live_samples; l; l = l->next)
  {
    dt_colorpicker_sample_t *const sample = l->data;
    if(sample->locked) continue;
    while(i < request->count && request->samples[i].id < sample->id) i++;
    if(i == request->count || !_same_selection(&request->samples[i], sample))
      refresh = TRUE;
    else if(obs->colors[i].scope_profile)
      sample->result = obs->colors[i];
  }

  if(request->restricted != _restricted(picker) || (request->restricted && !match)
     || !darktable.lib->proxy.histogram.publish(darktable.lib->proxy.histogram.module, &obs->scope))
    refresh = TRUE;
  // a worker may have restarted before GTK queued the changed selection
  if(refresh)
  {
    dt_dev_invalidate_preview(dev);
    dt_control_queue_redraw_center();
  }
  return match && obs->picked;
}

typedef struct dt_preview_query_t
{
  dt_iop_module_t *module;
  dt_imgid_t image;
  gboolean output;
  dt_preview_measure_t measure;
  dt_preview_apply_t apply;
  const dt_iop_params_t *params;
  unsigned char request[] DT_ALIGNED_ARRAY;
} dt_preview_query_t;

void dt_preview_cancel_measurement(dt_iop_module_t *module)
{
  g_clear_pointer(&module->preview_measurement, g_bytes_unref);
}

void dt_preview_request_measurement(dt_iop_module_t *module, const gboolean output,
                                    const void *request, const size_t size,
                                    dt_preview_measure_t measure, dt_preview_apply_t apply)
{
  dt_develop_t *const dev = module->dev;
  const size_t offset = dt_round_size(size, DT_CACHELINE_BYTES);
  const size_t total = sizeof(dt_preview_query_t) + offset + module->params_size;
  dt_preview_query_t *const query = dt_alloc_aligned(total);
  if(!query) return;
  query->module = module;
  query->image = dev->image_storage.id;
  query->output = output;
  query->measure = measure;
  query->apply = apply;
  if(size) memcpy(query->request, request, size);
  query->params = memcpy(query->request + offset, module->params, module->params_size);
  dt_preview_cancel_measurement(module);
  module->preview_measurement = g_bytes_new_with_free_func(query, total, dt_free_align_ptr, query);
  dt_dev_pixelpipe_capture_observations(dev);
  dt_dev_invalidate_preview(dev);
  dt_control_queue_redraw_center();
}

static const dt_preview_query_t *_query(const dt_dev_observations_t *obs, const dt_iop_module_t *module)
{
  for(const GSList *l = obs->request->queries; l; l = l->next)
  {
    const dt_preview_query_t *const q = g_bytes_get_data(l->data, NULL);
    if(q->module == module) return q;
  }
  return NULL;
}

static void _apply_queries(dt_develop_t *dev, const dt_dev_observations_t *obs)
{
  for(const GSList *l = obs->request->queries; l; l = l->next)
  {
    // applying a previous answer can change the next module's input
    if(dt_pipe_status(dev->preview_pipe) != DT_DEV_PIXELPIPE_VALID) break;
    const dt_preview_query_t *const q = g_bytes_get_data(l->data, NULL);
    dt_iop_module_t *const module = q->module;
    // the request itself identifies a click, including two clicks on the same rectangle
    if(!g_list_find(dev->iop, module) || module->preview_measurement != l->data) continue;
    dt_preview_cancel_measurement(module);
    GBytes *const answer = g_hash_table_lookup(obs->answers, q);
    if(!answer || q->image != dev->image_storage.id || !module->enabled
       || memcmp(module->params, q->params, module->params_size)) continue;
    q->apply(module, q->request, answer);
  }
}

static gint _result_for_module(gconstpointer data, gconstpointer module)
{
  const dt_dev_readout_t *const plane = data;
  return plane->module != module;
}

gboolean dt_dev_pixelpipe_read_result(const dt_iop_module_t *module, void *data, const size_t size)
{
  const dt_develop_t *const dev = module->dev;
  dt_dev_pixelpipe_t *const pipe = dev->full.pipe;
  dt_pthread_mutex_lock(&pipe->backbuf_mutex);
  const gboolean current = dt_pipe_status(pipe) == DT_DEV_PIXELPIPE_VALID
    && pipe->output_imgid == dev->image_storage.id && !dev->gui_leaving;
  const GSList *const item = current && pipe->observations
    ? g_slist_find_custom(pipe->observations->results, module, _result_for_module) : NULL;
  if(item)
  {
    const dt_dev_readout_t *const result = item->data;
    assert(g_bytes_get_size(result->value) == size);
    memcpy(data, g_bytes_get_data(result->value, NULL), size);
  }
  dt_pthread_mutex_unlock(&pipe->backbuf_mutex);
  return item != NULL;
}

// preview-finished signals can queue up. Take the current frame's results
// once, then release the frame lock before any widget or history callback
void dt_dev_pixelpipe_apply_observations(dt_develop_t *dev)
{
  dt_dev_pixelpipe_t *const pipe = dev->preview_pipe;
  dt_pthread_mutex_lock(&pipe->backbuf_mutex);
  dt_dev_observations_t *const obs = pipe->observations;
  pipe->observations = NULL;
  const gboolean current = dt_pipe_status(pipe) == DT_DEV_PIXELPIPE_VALID
    && pipe->output_imgid == dev->image_storage.id && !dev->gui_leaving;
  dt_pthread_mutex_unlock(&pipe->backbuf_mutex);

  if(obs && current)
  {
    for(const GList *n = dev->iop; n; n = n->next)
    {
      dt_iop_module_t *const module = n->data;
      if(!module->preview_data) continue;
      const GSList *const item = g_slist_find_custom(obs->results, module, _result_for_module);
      if(item) dt_preview_data_apply(module->preview_data, item->data);
      else dt_preview_data_invalidate(module->preview_data);
    }
    for(GSList *l = obs->histograms; l; l = l->next)
    {
      dt_module_histogram_t *const h = l->data;
      dt_iop_module_t *const m = h->module;
      if(!g_list_find(dev->iop, m)) continue;
      free(m->histogram);
      m->histogram = h->bins;
      h->bins = NULL;
      m->histogram_stats = h->stats;
      memcpy(m->histogram_max, h->maximum, sizeof(h->maximum));
      if(m->widget) dt_control_queue_redraw_widget(m->widget);
    }
    if(_apply_samples(obs, dev))
    {
      dt_iop_module_t *const m = obs->request->module;
      for_four_channels(c)
      {
        m->picked_color[c] = obs->input[DT_PICK_MEAN][c];
        m->picked_color_min[c] = obs->input[DT_PICK_MIN][c];
        m->picked_color_max[c] = obs->input[DT_PICK_MAX][c];
        m->picked_output_color[c] = obs->output[DT_PICK_MEAN][c];
        m->picked_output_color_min[c] = obs->output[DT_PICK_MIN][c];
        m->picked_output_color_max[c] = obs->output[DT_PICK_MAX][c];
      }
      DT_CONTROL_SIGNAL_RAISE(DT_SIGNAL_CONTROL_PICKERDATA_READY, m, pipe);
    }
    _apply_queries(dev, obs);
  }
  _discard_observations(obs);
}

static void _pick(const dt_dev_observations_t *obs,
                  const dt_dev_pixelpipe_iop_t *piece,
                  const dt_iop_buffer_dsc_t *dsc,
                  const void *pixels,
                  const dt_iop_roi_t *roi,
                  const dt_iop_colorspace_type_t cst,
                  const dt_pixelpipe_picker_source_t source,
                  lib_colorpicker_stats result,
                  const int devid,
                  float *buffer,
                  const size_t bufsize)
{
  for_four_channels(c)
  {
    result[DT_PICK_MIN][c] = FLT_MAX;
    result[DT_PICK_MAX][c] = -FLT_MAX;
    result[DT_PICK_MEAN][c] = 0.f;
  }
  int box[4];
  const dt_picker_selection_t *const sample = obs->request->samples;
  if(dt_color_picker_box(piece, roi, sample, source, box)) return;

  const dt_iop_order_iccprofile_info_t *const profile = piece->plan.profile;
  dt_print_pipe(DT_DEBUG_PIPE | DT_DEBUG_PICKER,
                source == PIXELPIPE_PICKER_INPUT ? "pixelpipe IN picker" : "pixelpipe OUT picker",
                piece->pipe, piece->module, devid, roi, NULL,
                "%s -> %s, %sbox %d/%d -- %d/%d", dt_iop_colorspace_to_name(cst),
                dt_iop_colorspace_to_name(obs->request->cst), sample->denoise ? "denoised " : "",
                box[0], box[1], box[2], box[3]);

#ifdef HAVE_OPENCL
  if(devid > DT_DEVICE_CPU)
  {
    cl_mem img = (cl_mem)pixels;
    if(dt_color_picker_helper_cl(devid, dsc, img, roi, box, sample->denoise,
                                 result, cst, obs->request->cst, profile))
      return;

    // where a reduction has no device kernel, read only the selected box
    const size_t origin[2] = { box[0], box[1] };
    const size_t region[2] = { box[2] - box[0], box[3] - box[1] };
    const size_t bpp = dt_iop_buffer_dsc_to_bpp(dsc);
    const size_t bytes = region[0] * region[1] * bpp;
    float *const tmp = bufsize >= bytes ? buffer : dt_alloc_aligned(bytes);
    if(!tmp) return;
    if(dt_opencl_read_host_from_image_raw(devid, tmp, img, origin, region,
                                         region[0] * bpp, TRUE) == CL_SUCCESS)
    {
      const dt_iop_roi_t area = { roi->x + box[0], roi->y + box[1], region[0], region[1], roi->scale };
      const int local[4] = { 0, 0, area.width, area.height };
      dt_color_picker_helper(dsc, tmp, &area, local, sample->denoise,
                             result, cst, obs->request->cst, profile);
    }
    if(tmp != buffer) dt_free_align(tmp);
    return;
  }
#endif
  dt_color_picker_helper(dsc, pixels, roi, box, sample->denoise, result, cst, obs->request->cst, profile);
}

static void _pick_module(dt_dev_observations_t *obs, dt_dev_pixelpipe_iop_t *piece,
                         const void *input, const void *output,
                         const dt_iop_roi_t *roi_in, const dt_iop_roi_t *roi_out,
                         const dt_iop_colorspace_type_t in_cst, const dt_iop_colorspace_type_t out_cst,
                         const int devid, float *buffer, const size_t bufsize)
{
  _pick(obs, piece, &piece->dsc_in, input, roi_in, in_cst, PIXELPIPE_PICKER_INPUT,
        obs->input, devid, buffer, bufsize);
  _pick(obs, piece, &piece->plan.format, output, roi_out, out_cst, PIXELPIPE_PICKER_OUTPUT,
        obs->output, devid, buffer, bufsize);
  obs->picked = TRUE;
}

// gamma is the final host operation. Its output stays borrowed until
// publication, with separate storage only for mask display and native inks
typedef struct dt_preview_readout_t
{
  dt_dev_observations_t *observations;
  const dt_dev_pixelpipe_iop_t *piece;
  dt_iop_roi_t roi;
  const float *pixels;
  float *scratch;
  float *inks;
} dt_preview_readout_t;

static void _measure_preview(dt_develop_t *dev, dt_dev_pixelpipe_t *pipe,
                             const dt_iop_buffer_dsc_t *dsc, const dt_preview_readout_t *readout)
{
  dt_dev_observations_t *const obs = readout->observations;
  const dt_dev_measurements_t *const request = obs->request;
  const dt_iop_roi_t *const roi = &readout->roi;
  const dt_color_encoding_t *const view = &pipe->view_encoding;
  const dt_iop_order_iccprofile_info_t *const profile =
    dt_ioppr_add_profile_info_for_content(dev, view->type, view->filename,
                                         view->profile, INTENT_RELATIVE_COLORIMETRIC);
  const dt_iop_order_iccprofile_info_t *const scope = dt_ioppr_get_scope_profile_info(dev, view);
  const dt_color_encoding_t *const device = &pipe->output.device;
  const dt_iop_order_iccprofile_info_t *const gtk_profile = request->count
    ? dt_ioppr_add_profile_info_for_content(dev, device->type, device->filename,
                                            device->profile, INTENT_RELATIVE_COLORIMETRIC)
    : NULL;
  // a restricted selection outside the crop has no pixels
  dt_histogram_roi_t area = { .width = roi->width, .height = roi->height,
                              .crop_right = request->restricted ? roi->width : 0,
                              .crop_bottom = request->restricted ? roi->height : 0 };
  for(unsigned int i = 0; i < request->count; i++)
  {
    const dt_picker_selection_t *const sample = &request->samples[i];
    int box[4];
    if(dt_color_picker_box(readout->piece, roi, sample, PIXELPIPE_PICKER_INPUT, box)) continue;
    if(i == 0 && request->restricted)
    {
      area.crop_x = box[0];
      area.crop_y = box[1];
      area.crop_right = roi->width - box[2];
      area.crop_bottom = roi->height - box[3];
    }

    dt_picker_result_t *const result = &obs->colors[i];
    if(!dt_color_picker_rgb_stats(dsc, readout->pixels, roi, box, sample->denoise, result,
                                  profile, scope)) continue;
    result->has_ink = readout->inks != NULL;
    if(readout->inks)
      dt_color_picker_helper(dsc, readout->inks, roi, box, sample->denoise, result->ink,
                             IOP_CS_RGB, IOP_CS_RGB, NULL);
    if(profile && gtk_profile && gtk_profile != profile)
      dt_ioppr_transform_image_colorspace_rgb(result->display[0], result->display[0], DT_PICK_N, 1,
                                              profile, gtk_profile, "picker swatch");
  }
  request->scope.measure(&request->scope, &obs->scope, readout->pixels, &area, profile, scope);
  obs->scope.imgid = pipe->image.id;
}

// returns TRUE if blend process need the module default colorspace
static gboolean _transform_for_blend(const dt_iop_module_t *const self,
                                     const dt_dev_pixelpipe_iop_t *const piece)
{
  const dt_develop_blend_params_t *const d = piece->blendop_data;
  return d && (d->mask_mode != DEVELOP_MASK_DISABLED) && (self->flags() & IOP_FLAGS_SUPPORTS_BLENDING);
}

// Is it worth to use a dt_iop_flags_t for this ?
static inline gboolean _piece_may_tile(const dt_dev_pixelpipe_iop_t *piece)
{
  // a tile cannot publish the whole operation's raster plane
  return piece->process_tiling_ready
        && piece->region != DT_DEV_REGION_WHOLE
        && (!piece->plan.readout || piece->readout_source == DT_DEV_READOUT_PREVIEW_INPUT)
        && !((piece->module->flags() & IOP_FLAGS_WRITE_RASTER)
             && (piece->plan.raster_ids || piece->pipe->store_all_raster_masks))
        && !piece->plan.display
        && piece != piece->pipe->detail_source;
}

/* About the module-in-focus blending cache
  Processing a piece in the pixelpipe is basically
    a) call the module->process
    b) possibly blend output of (a) to pipe output
  As (a) can be very demanding and it's output does not change if we only change any
  blending parameter we check for this situation if
    - there is a module in focus and
    - we process any pipe writing to screen.

  The key stops at the operation before blending the focused module.

  As modules might change internal mask visualizing modes not visible via parameters
  we clear the blending cache line whenever we invalidate pixelpipe cache lines.
*/
static inline dt_hash_t _bcache_hash(const dt_dev_pixelpipe_iop_t *piece,
                                     const dt_iop_roi_t *roi)
{
  const dt_hash_t input = dt_dev_pixelpipe_piece_hash(piece, roi, FALSE);
  return dt_hash(input, &piece->plan.operation, sizeof(piece->plan.operation));
}

static inline gboolean _piece_fast_blend(const dt_dev_pixelpipe_iop_t *piece)
{
  const dt_iop_module_t *module = piece->module;
  return dt_pipe_is_canvas(piece->pipe)
         && !piece->pipe->nocache && !piece->plan.display && !piece->plan.readout
         && dt_pipe_has_focus(piece)
         // IOP_FLAGS_NO_MASKS modules (retouch, spots) consume their drawn forms
         // inside process(), so the cached output depends on shape geometry that
         // the fast-blend hash ignores. Skip the fast path for them.
         && !(module->flags() & IOP_FLAGS_NO_MASKS)
         && piece->plan.blend_cst != IOP_CS_NONE;
}

static inline float *_read_fast_blendcache(dt_dev_pixelpipe_t *pipe, const dt_hash_t hash)
{
  if(hash == DT_INVALID_HASH || hash != pipe->bcache_hash) return NULL;
  return pipe->bcache_data;
}

static inline float *_get_fast_blendcache(const size_t nfloats,
                                          const dt_hash_t phash,
                                          dt_dev_pixelpipe_t *pipe)
{
  const size_t size = nfloats * sizeof(float);
  if(phash == DT_INVALID_HASH || size > _cache_limit(pipe)) return NULL;
  if(pipe->bcache_size != size)
  {
    _free_blend_cache(pipe);
    pipe->bcache_data = dt_alloc_align_float(nfloats);
    if(!pipe->bcache_data) return NULL;
    pipe->bcache_size = size;
  }
  pipe->bcache_hash = phash;
  return pipe->bcache_data;
}

/* use _module_pipe_stop() to test for the just processed module leaving a flag
   to shutdown the pipeline immediately.
   All dt_dev_pixelpipe_stopper_t enums are served here,
   taking care about cacheline invalidations.
*/
static inline dt_dev_pixelpipe_stopper_t _module_pipe_stop(const dt_dev_pixelpipe_iop_t *piece,
                                                           float *outcacheline)
{
  dt_dev_pixelpipe_t *const pipe = piece->pipe;
  const dt_iop_module_t *const module = piece->module;
  const dt_dev_pixelpipe_stopper_t stopper = dt_atomic_get_int(&pipe->shutdown);

  if(stopper <= DT_DEV_PIXELPIPE_PROCESSING)
    return DT_DEV_PIXELPIPE_STOP_NO;

  /** Ignore some UI shutdown requests
      As every shutdown request is restarting the pipe it's better to ignore them
      by resetting shutdown to DT_DEV_PIXELPIPE_PROCESSING if
      - we do mask visualizing or are in fast pipe mode
      - we are very late in the pipe using "colorout" as reference
      - we received DT_DEV_PIXELPIPE_STOP_DATA very early while pipe processing,
        this happes when dragging a slider on systems without fast OpenCL graphics
  */
  const gboolean simple =
           stopper == DT_DEV_PIXELPIPE_STOP_NODES
        || stopper == DT_DEV_PIXELPIPE_STOP_HQ
        || stopper == DT_DEV_PIXELPIPE_STOP_ZOOM
        || stopper == DT_DEV_PIXELPIPE_STOP_DATA;

  // colorout as a marker for "late in the pipe"
  const gboolean ignore_late = simple && piece->iop_order >= pipe->colorout_order;

  const gboolean ignore_visual = (stopper == DT_DEV_PIXELPIPE_STOP_ZOOM || stopper == DT_DEV_PIXELPIPE_STOP_DATA)
                              && (dt_pipe_mask_display(pipe) || dt_pipe_is_fast(pipe));

  const gboolean ignore_early = stopper == DT_DEV_PIXELPIPE_STOP_DATA
                              && pipe->edit
                              && pipe->edit->iop_order > piece->iop_order;

  if(ignore_late || ignore_visual || ignore_early)
  {
    dt_print_pipe(DT_DEBUG_PIPE, "ignore shutdown", pipe, module, pipe->devid, NULL, NULL,"%s because of %s%s%s%s",
        dt_dev_pixelpipe_shutdown_to_str(stopper),
        ignore_early ? "early " : "",
        ignore_late ? "late " : "",
        ignore_visual && dt_pipe_is_fast(pipe) ? "fast pipe " : "",
        ignore_visual && dt_pipe_mask_display(pipe) ? "mask visual" : "");
    dt_atomic_set_int(&pipe->shutdown, DT_DEV_PIXELPIPE_PROCESSING);
    return DT_DEV_PIXELPIPE_STOP_NO;
  }

  dt_print_pipe(DT_DEBUG_PIPE, "module pipe stop",
      pipe, module, pipe->devid, NULL, NULL, "%s",
      dt_dev_pixelpipe_shutdown_to_str(stopper));

  dt_dev_pixelpipe_invalidate_cacheline(pipe, outcacheline, NULL);

  if(simple)
    return stopper;

  if(stopper == DT_DEV_PIXELPIPE_STOP_PIECE)
  {
    dt_dev_pixelpipe_cache_invalidate_later(pipe, piece->iop_order, "piece shutdown: ");
    return stopper;
  }

  /** There was no valid shutdown mode, this should never happen and would be a
      definite bug.
      Just in case we fetch this and flush the pipe cache
  */
  dt_dev_pixelpipe_cache_invalidate_later(pipe, 0, "module pipe abort: ");
  return stopper;
}

gboolean dt_dev_piece_shutdown(dt_dev_pixelpipe_iop_t *piece, const gboolean test)
{
  /** If the remaining payload of the testing piece is small, we prefer to continue processing
      and thus return FALSE to possibly avoid the costly DT_DEV_PIXELPIPE_STOP_PIECE shutdown
      mode (invalidating all following cachelines).
  */
  if(!test)
    return FALSE;

  const dt_dev_pixelpipe_stopper_t stopper = dt_atomic_get_int(&piece->pipe->shutdown);
  if(stopper <= DT_DEV_PIXELPIPE_PROCESSING)
    return FALSE;

  /** There is a pending shutdown request while processing a piece with high payload.
      By setting shutdown to DT_DEV_PIXELPIPE_STOP_PIECE we deligate the shutdown to
      _module_pipe_stop() and enforce cacheline invalidations for iop_orders following
      the testing module.
  */
  dt_atomic_set_int(&piece->pipe->shutdown, DT_DEV_PIXELPIPE_STOP_PIECE);
  return TRUE;
}

void dt_dev_prepare_piece_cfa(dt_dev_pixelpipe_iop_t *piece, const dt_iop_roi_t *roi)
{
  dt_iop_module_t *module = piece->module;
  if(module && (piece->plan.input_cst == IOP_CS_RAW
              || module->default_colorspace(module, piece->pipe, piece) == IOP_CS_RAW))
  {
    piece->filters = dt_rawspeed_crop_dcraw_filters(piece->dsc_in.filters, roi->x, roi->y);
    for(int ii = 0; ii < 6; ++ii)
    {
      for(int jj = 0; jj < 6; ++jj)
      {
        piece->xtrans[jj][ii] = piece->dsc_in.xtrans[(jj + roi->y) % 6][(ii + roi->x) % 6];
      }
    }
  }
}

static inline gboolean _piece_wants_blending(const dt_dev_pixelpipe_iop_t *piece)
{
  if(piece->pipe->bypass_blendif && (dt_pipe_has_focus(piece) || piece->plan.display))
    return FALSE;

  if(piece->pipe->mask_display == DT_DEV_PIXELPIPE_DISPLAY_PASSTHRU)
    return FALSE;

  const dt_develop_blend_params_t *const d = piece->blendop_data;
  return d && (d->mask_mode & DEVELOP_MASK_ENABLED);
}

static void _cpu_benchmark(dt_dev_pixelpipe_t *pipe,
                           dt_iop_module_t *module,
                           dt_dev_pixelpipe_iop_t *piece,
                           float *in,
                           float *out,
                           const dt_iop_roi_t *roi_out,
                           const dt_iop_roi_t *roi_in)
{
  dt_times_t start;
  dt_times_t end;
  const int old_muted = darktable.unmuted;
  darktable.unmuted = 0;
  const gboolean full = dt_pipe_is_full(pipe);
  const int counter = full ? 100 : 50;
  const float mpix = (roi_out->width * roi_out->height) / 1.0e6;

  dt_get_times(&start);
  if(module->process_plain)
  {
    for(int i = 0; i < counter; i++)
      module->process_plain(module, piece, in, out, roi_in, roi_out);
  }
  dt_get_times(&end);
  const float clock = (end.clock - start.clock) / (float) counter;
  dt_print(DT_DEBUG_ALWAYS,
      "[bench module %s plain] `%s' takes %8.5fs,%7.2fmpix,%9.3fpix/us",
      full ? "full" : "export", module->op, clock, mpix, mpix/clock);
  darktable.unmuted = old_muted;
}

// the source may be the original image or a published cache line. Only a
// conversion buffer owned by this invocation can be converted in place
static float *_convert_host(dt_dev_pixelpipe_iop_t *piece, const float *source, float *pixels,
                            const dt_iop_roi_t *roi, dt_iop_colorspace_type_t *space,
                            const dt_iop_colorspace_type_t target)
{
  if(*space == target || *space == IOP_CS_RAW || target == IOP_CS_RAW) return pixels;
  float *const out = source == pixels ? dt_iop_image_alloc(roi->width, roi->height, 4) : pixels;
  if(!out) return NULL;
  dt_ioppr_transform_image_colorspace(piece->module, pixels, out, roi->width, roi->height,
                                      *space, target, space, dt_ioppr_get_pipe_work_profile_info(piece->pipe));
  return out;
}

#ifdef HAVE_OPENCL
static inline gboolean _opencl_pipe_isok(const dt_dev_pixelpipe_t *pipe)
{
  return darktable.opencl->inited
         && !darktable.opencl->stopped
         && pipe->opencl_enabled
          && (pipe->devid > DT_DEVICE_CPU);
}

static cl_int _opencl_benchmark(dt_dev_pixelpipe_t *pipe,
                                dt_iop_module_t *module,
                                dt_dev_pixelpipe_iop_t *piece,
                                const cl_mem bin,
                                const dt_iop_roi_t *roi_out,
                                const dt_iop_roi_t *roi_in,
                                const size_t bpp)
{
  dt_times_t bench;
  dt_times_t end;
  cl_mem bout = dt_opencl_alloc_device(pipe->devid, roi_out->width, roi_out->height, bpp);
  if(bout == NULL) return CL_MEM_OBJECT_ALLOCATION_FAILURE;

  const int old_muted = darktable.unmuted;
  darktable.unmuted = 0;
  const gboolean full = dt_pipe_is_full(pipe);
  const float mpix = (roi_out->width * roi_out->height) / 1.0e6;
  const int counter = full ? 100 : 50;
  cl_int err = CL_SUCCESS;
  dt_get_times(&bench);
  for(int i = 0; i < counter && bout != NULL && err == CL_SUCCESS; i++)
    err = module->process_cl(module, piece, bin, bout, roi_in, roi_out);
  dt_get_times(&end);
  const float clock = (end.clock - bench.clock) / (float)counter;
  dt_print(DT_DEBUG_ALWAYS,
      "[bench module %s GPU]%s `%s' takes %8.5fs,%7.2fmpix,%9.3fpix/us",
      full ? "full" : "export",
      err == CL_SUCCESS ? "" : " error",
      module->op, clock, mpix, mpix/clock);
  dt_opencl_release_mem_object(bout);
  darktable.unmuted = old_muted;
  return err;
}

static void _diff_statistics(const dt_iop_module_t *self,
                             const dt_iop_roi_t *roi,
                             const float *const dat_a,  // output CPU
                             float *const dat_b,  // output OpenCL
                             const int ch,
                             const int devid,
                             const gboolean visualize,
                             const float scale)
{
  const int width = roi->width;
  const int height = roi->height;
  const size_t npix = (size_t)width * height;

  double sum = 0.0;
  double sum2 = 0.0;
  double max_abs = 0.0;
  double lev = 0.0f;

  DT_OMP_FOR(reduction(+ : sum, sum2, lev) reduction(max : max_abs))
  for(size_t i = 0; i < npix * ch; i+=ch)
  {
    // We don't calculate per RGB channel but define a RGB pixel as average of three
    const double a = ch == 1 ? dat_a[i] : (dat_a[i] + dat_a[i+1] + dat_a[i+2]) / 3.0;
    const double b = ch == 1 ? dat_b[i] : (dat_b[i] + dat_b[i+1] + dat_b[i+2]) / 3.0;
    const double d = a - b;
    const double ad = fabs(d);

    lev += (double)max3f(&dat_b[i]) + b;
    sum += d;
    sum2 += d * d;
    if(ad > max_abs)
      max_abs = ad;
  }

  const double mean = sum / (double)npix;
  const double var = fmax(sum2 / (double)npix - mean * mean, 0.0);
  const float stddev = (float)sqrt(var);
  const float ilevel = 0.1f / (float)(lev / (double)npix);

  int outrange_2 = 0;
  int outrange_4 = 0;
  int outliers = 0;
  int critical = 0;

  const size_t per32 = DT_CACHELINE_BYTES / 4;
  int32_t *errpos = dt_calloc_aligned(dt_get_num_threads() * DT_CACHELINE_BYTES);
  float *errlevel = dt_calloc_aligned(dt_get_num_threads() * DT_CACHELINE_BYTES);

  DT_OMP_FOR(reduction(+ : outrange_2, outrange_4, outliers, critical))
  for(size_t i = 0; i < npix * ch; i+=ch)
  {
    const float a = ch == 1 ? dat_a[i] : (dat_a[i] + dat_a[i+1] + dat_a[i+2]) / 3.0f;
    const float b = ch == 1 ? dat_b[i] : (dat_b[i] + dat_b[i+1] + dat_b[i+2]) / 3.0f;
    const float ad = fabsf(a - b);
    const int idx = dt_get_thread_num() * per32;
    if(ad > errlevel[idx])
    {
      errlevel[idx] = ad;
      errpos[idx] = (int)(i / ch);
    }

    outrange_2 += ad > 2.0f * stddev ? 1 : 0;
    outrange_4 += ad > 4.0f * stddev ? 1 : 0;
    outliers += ad > 8.0f * stddev ? 1 : 0;
    critical += ad > 1e-4f * scale ? 1 : 0;
    if(visualize)
    {
      /** We are interested in locations with an error > 2S having a signal above "black".
          As we bypass the data through the pipe we nomalize the dark background.
      */
      const gboolean relevant = stddev / scale > 1e-10f && ad > 2.0f * stddev && b > 1e-8f * scale;
      const float sigerror = relevant ? MAX(0.0f, ad / stddev - 2.0f)  : 0.0f;
      const float viserror = relevant ? 0.2f * sqrf(0.5f * sigerror) : 0.0f;
      for(int c = 0; c < MIN(ch, 3); c++)
      {
        dat_b[i+c] = fminf(0.2f, dat_b[i+c] * ilevel);
        dat_b[i+c] += viserror;
      }
    }
  }

  int maxpnt = 0;
  for(int i = per32; i < dt_get_num_threads() * per32; i += per32)
    if(errlevel[i] > errlevel[maxpnt]) maxpnt = i;

  char position[64] = { 0 };
  if(errlevel[maxpnt] > 1e-8)
    snprintf(position, sizeof(position), "%d/%d", errpos[maxpnt] % width, errpos[maxpnt] / width);

  char criticals[256] = { 0 };
  if(critical > 0)
    snprintf(criticals, sizeof(criticals), "  critical: %d %3.1f%%", critical, 100.0f * (float)critical / (float)npix);

  dt_free_align(errpos);
  dt_free_align(errlevel);
  dt_print_pipe(DT_DEBUG_ALWAYS, "OpenCL diff stats", NULL, self, devid, NULL, NULL,
           "(%4dx%4d) max=%.5e %10s  std=%.5e  mean=%+.5e  S2:%7d %4.1f%%   S4:%7d %4.1f%%   S8:%6d %3.1f%%%s",
           width, height, max_abs / scale, position, stddev / scale, mean / scale,
           outrange_2, 100.0f * (float)outrange_2 / (float)npix,
           outrange_4, 100.0f * (float)outrange_4 / (float)npix,
           outliers, 100.0f * (float)outliers / (float)npix,
           criticals);
}

static gboolean _want_diff_against_cpu(const dt_iop_module_t *module,
                                      const int ch,
                                      const int cho,
                                      gboolean *do_diffstat,
                                      gboolean *do_dumpfile)
{
  *do_diffstat = darktable.cldiff_stats && (cho == 1 || cho == 4);
  *do_dumpfile = (ch == 4 || ch == 16 || ch == 2) // input supports 1/4 channel floats and 1ch uint16
              && (cho == 1 || cho == 4)           // output for 1/4 channel floats
              && (dt_str_commasubstring(darktable.dump_diff_pipe, module->op)
                || dt_str_commasubstring(darktable.dump_diff_pipe, "complete"));
  return *do_diffstat || *do_dumpfile;
}

// runs the module's CPU process() on the input and pipe dsc the OpenCL code
// got and compares the result with clout, which holds the error image
// afterwards if visualize is set. ch is the input's bytes per pixel, cho the
// output's floats per pixel
static void _diff_against_cpu(dt_dev_pixelpipe_t *pipe,
                              dt_iop_module_t *module,
                              dt_dev_pixelpipe_iop_t *piece,
                              const void *clin,
                              float *clout,
                              const dt_iop_roi_t *roi_out,
                              const dt_iop_roi_t *roi_in,
                              const int ch,
                              const int cho,
                              const int cst,
                              const gboolean visualize,
                              const gboolean do_diffstat,
                              const gboolean do_dumpfile)
{
  const int ow = roi_out->width;
  const int oh = roi_out->height;
  float *cpudata = dt_alloc_align_float((size_t)ow * oh * cho);
  if(!cpudata) return;

  const int old_devid = pipe->devid;
  pipe->devid = DT_DEVICE_CPU;
  module->process(module, piece, clin, cpudata, roi_in, roi_out);
  pipe->devid = old_devid;

  if(cst == IOP_CS_LAB)
  {
    for(size_t k = 0; k < (size_t)ow * oh * cho; k+=cho)
    {
      dt_aligned_pixel_t XYZ;
      dt_Lab_to_XYZ(cpudata + k, XYZ);
      dt_XYZ_to_linearRGB(XYZ, cpudata + k);
      dt_Lab_to_XYZ(clout + k, XYZ);
      dt_XYZ_to_linearRGB(XYZ, clout + k);
    }
  }
  if(do_diffstat)
    _diff_statistics(module, roi_out, cpudata, clout, cho, pipe->devid, visualize, dt_iop_get_processed_maximum(piece));
  if(do_dumpfile)
    dt_dump_pipe_diff_pfm(module->op, clout, cpudata, ow, oh, cho,
                                    dt_dev_pixelpipe_type_to_str(pipe->type));
  if(do_diffstat && visualize && cst == IOP_CS_LAB)
  {
    for(size_t k = 0; k < (size_t)ow * oh * cho; k+=cho)
    {
      dt_aligned_pixel_t XYZ;
      dt_linearRGB_to_XYZ(clout + k, XYZ);
      dt_XYZ_to_Lab(XYZ, clout + k);
    }
  }
  dt_free_align(cpudata);
}

static inline gboolean _avoid_cl_module(const dt_dev_pixelpipe_iop_t *piece)
{
  const dt_opencl_device_t *cldid = &darktable.opencl->dev[piece->pipe->devid];
  return cldid->avoid && dt_str_commasubstring(cldid->avoid, piece->module->op);
}

#endif

static void _request_raster(const dt_dev_pixelpipe_iop_t *sink, const char *op,
                            const int instance, const dt_mask_id_t id)
{
  dt_dev_pixelpipe_iop_t *const src = dt_dev_pixelpipe_raster_source(sink, op, instance);
  if(src && !g_slist_find(src->plan.raster_ids, GINT_TO_POINTER(id)))
    src->plan.raster_ids = g_slist_prepend(src->plan.raster_ids, GINT_TO_POINTER(id));
}

static gboolean _request_mask_inputs(const dt_masks_point_group_t *pt,
                                     const dt_masks_form_t *form,
                                     const dt_masks_form_t *owner, void *sink)
{
  dt_dev_pixelpipe_iop_t *const piece = sink;
  if(pt->refinement.enabled && !feqf(pt->refinement.details, 0.f, 1e-6))
    piece->pipe->want_detail_mask = TRUE;
  if(form && (form->type & DT_MASKS_RASTER) && form->points)
  {
    const dt_masks_point_raster_t *const ref = form->points->data;
    _request_raster(piece, ref->source, ref->instance, ref->id);
  }
  return FALSE;
}

static void _window_mask(dt_iop_module_t *self, dt_dev_pixelpipe_iop_t *piece,
                         const float *in, float *out, const dt_iop_roi_t *roi_in,
                         const dt_iop_roi_t *roi_out)
{
  dt_iop_copy_image_roi(out, in, 1, roi_in, roi_out);
}

// finalscale can round a full delivery to fewer rows than the sensor
// supplied. Propagate the complete frame through the same transforms as
// the viewport. Only the last global operation needs the larger request
static dt_dev_pixelpipe_iop_t *_analysis_domain(const dt_dev_pixelpipe_t *pipe,
                                                dt_dev_pixelpipe_iop_t *last,
                                                const dt_iop_roi_t *request, dt_iop_roi_t *full)
{
  dt_dev_pixelpipe_iop_t *target = last;
  while(target && target->region != DT_DEV_REGION_WHOLE)
    target = target->plan.previous;
  if(!target) return NULL;

  const int width = pipe->processed_width * request->scale;
  const int height = pipe->processed_height * request->scale;
  *full = (dt_iop_roi_t){ .width = width, .height = height, .scale = request->scale };
  if(!memcmp(full, request, sizeof(*full))) return NULL;

  // some callbacks also set processing parameters, so plan the actual
  // viewport last and keep the probe from disabling device processing
  for(dt_dev_pixelpipe_iop_t *p = last; p != target; p = p->plan.previous)
  {
    const dt_iop_roi_t out = *full;
    const gboolean ready = p->process_cl_ready;
    p->module->modify_roi_in(p->module, p, &out, full);
    p->process_cl_ready = ready;
  }
  return target;
}

// a hit can skip processing, but later mask consumers still need the
// current coordinate mapping at every boundary, including skipped ones
static void _plan_regions(dt_dev_pixelpipe_t *pipe, dt_dev_pixelpipe_iop_t *last,
                          const dt_iop_roi_t *output)
{
  dt_iop_roi_t full;
  const dt_dev_pixelpipe_iop_t *const target = _analysis_domain(pipe, last, output, &full);
  for(dt_dev_pixelpipe_iop_t *p = last; p; p = p->plan.previous)
  {
    p->processed_roi_out = p->processed_roi_in = *output;
    p->plan.distort_mask = p->module->distort_mask;
    if(p == target)
    {
      // a distortion may request extra padding for a particular window
      dt_iop_roi_t *const in = &p->processed_roi_in;
      in->x = MIN(full.x, output->x);
      in->y = MIN(full.y, output->y);
      in->width = MAX(full.x + full.width, output->x + output->width) - in->x;
      in->height = MAX(full.y + full.height, output->y + output->height) - in->y;
      if(memcmp(output, in, sizeof(*in))) p->plan.distort_mask = _window_mask;
    }
    else
      p->module->modify_roi_in(p->module, p, output, &p->processed_roi_in);
    if((darktable.unmuted & DT_DEBUG_PIPE)
       && (p->region == DT_DEV_REGION_WHOLE || dt_iop_module_modifies_roi_in(p->module)))
    {
      const gboolean modified = memcmp(output, &p->processed_roi_in, sizeof(*output));
      dt_print_pipe(DT_DEBUG_PIPE, modified ? "modified roi IN" : "identical roi IN",
                    pipe, p->module, DT_DEVICE_NONE, output, &p->processed_roi_in);
    }
    output = &p->processed_roi_in;
  }
}

// commit can precede a linked shape edit. Use the tree that this
// attempt will actually render, including module-owned cloning shapes
static dt_hash_t _hash_forms(dt_dev_pixelpipe_iop_t *piece, dt_hash_t hash)
{
  const dt_develop_blend_params_t *const bp = piece->blendop_data;
  if(!bp) return hash;
  GList *const forms = piece->pipe->forms;
  if(bp->mask_id && (piece->module->flags() & IOP_FLAGS_NO_MASKS))
  {
    dt_masks_form_t *const group = dt_masks_get_from_id_ext(forms, bp->mask_id);
    if(group)
    {
      const dt_hash_t owned = dt_masks_group_hash_ext(DT_INITHASH, group, forms);
      piece->plan.operation = dt_hash(piece->plan.operation, &owned, sizeof(owned));
      hash = dt_hash(hash, &owned, sizeof(owned));
    }
  }
  if(bp->mask_mode & (DEVELOP_MASK_MASK | DEVELOP_MASK_FLEXI))
  {
    const dt_mask_id_t id = dt_develop_blend_mask_group_id(piece->module, bp);
    dt_masks_form_t *const group = dt_masks_get_from_id_ext(forms, id);
    if(group) hash = dt_masks_group_hash_ext(hash, group, forms);
  }
  return hash;
}

static dt_dev_pixelpipe_iop_t *_plan_request(dt_dev_pixelpipe_t *pipe, const dt_develop_t *dev,
                                              const dt_dev_render_request_t *request,
                                              const dt_iop_module_t *picker)
{
  pipe->plan_complete = FALSE;
  pipe->plan_device = pipe->devid;
  pipe->want_detail_mask = FALSE;
  pipe->detail_source = NULL;
  dt_dev_pixelpipe_iop_t *last = NULL;
  _source_format(pipe, &pipe->dsc);
  dt_hash_t hash = _source_key(pipe);
  hash = dt_hash(hash, &pipe->input_profile_info, sizeof(pipe->input_profile_info));
  hash = dt_hash(hash, &pipe->work_profile_info, sizeof(pipe->work_profile_info));
  pipe->source_key = hash;

  // source resolution can depend on downstream requests, so establish
  // the entire active chain before resolving any piece
  for(GList *it = pipe->nodes; it; it = it->next)
  {
    dt_dev_pixelpipe_iop_t *const piece = it->data;
    _clear_plan(&piece->plan);
    // the previous frame may keep an analysis for GTK until this attempt
    if(pipe->nocache) piece->analysis_hash = DT_INVALID_HASH;
    const gboolean omit = request
      && ((request->omit_gamma && dt_iop_module_is_gamma(piece->module))
          || (request->omit_finalscale && dt_iop_module_is_finalscale(piece->module)));
    piece->plan = (dt_dev_pixelpipe_plan_t){
      .active = dt_dev_pixelpipe_piece_active(piece) && !omit, .previous = last
    };
    if(!piece->plan.active) continue;
    last = piece;
    if(piece->detail_roi) pipe->detail_source = piece;
    if(piece->module == pipe->view.display_owner && dt_pipe_is_full(pipe))
      piece->plan.display = pipe->view.operation_display;
    const dt_develop_blend_params_t *const bp = piece->blendop_data;
    if(!bp) continue;
    // a detail threshold also applies to uniform blending
    if((bp->mask_mode & DEVELOP_MASK_ENABLED) && !feqf(bp->details, 0.f, 1e-6))
      pipe->want_detail_mask = TRUE;
    if(dt_pipe_has_focus(piece) && dt_pipe_is_full(pipe) && bp->mask_mode != DEVELOP_MASK_DISABLED)
    {
      dt_dev_blend_view_t *const view = &piece->plan.blend_view;
      // details alone can produce a mask without a drawn or parametric input
      if((bp->mask_mode & (DEVELOP_MASK_MASK | DEVELOP_MASK_CONDITIONAL | DEVELOP_MASK_FLEXI))
         || bp->details != 0.f)
        view->mask = pipe->view.display;
      if(bp->mask_mode & DEVELOP_MASK_RASTER)
        view->raster = pipe->view.display;
      view->suppress = pipe->view.suppress && (bp->mask_mode & ~DEVELOP_MASK_ENABLED);
    }
    if(bp->mask_mode & DEVELOP_MASK_RASTER)
      _request_raster(piece, bp->raster_mask_source, bp->raster_mask_instance, bp->raster_mask_id);
    if(bp->mask_mode & DEVELOP_MASK_FLEXI)
    {
      const dt_mask_id_t group = dt_develop_blend_mask_group_id(piece->module, bp);
      dt_masks_group_walk(pipe->forms, dt_masks_get_from_id_ext(pipe->forms, group),
                          _request_mask_inputs, piece);
    }
  }

  if(!pipe->want_detail_mask) pipe->detail_source = NULL;
  if(request) _plan_regions(pipe, last, &request->roi);

  dt_hash_t geometry = DT_INITHASH;
  // profile boundaries follow the committed instance order even when an
  // export filter omits a conversion
  const dt_iop_order_iccprofile_info_t *profile = pipe->input_profile_info;
  const dt_iop_order_iccprofile_info_t *work_profile = NULL;
  for(GList *it = pipe->nodes; it; it = it->next)
  {
    dt_dev_pixelpipe_iop_t *const piece = it->data;
    dt_iop_module_t *const module = piece->module;
    dt_dev_pixelpipe_plan_t *const plan = &piece->plan;
    plan->input = hash;
    const gboolean colorout = dt_iop_module_is(module, "colorout");
    if(dt_iop_module_is(module, "colorin"))
      profile = work_profile = pipe->work_profile_info;
    else if(colorout)
    {
      profile = pipe->output_profile_info;
      work_profile = NULL;
    }
    plan->profile = profile;
    plan->work_profile = work_profile;
    if(plan->active)
    {
      if(!request)
      {
        piece->processed_roi_in = piece->buf_in;
        piece->processed_roi_out = piece->buf_out;
      }
      piece->dsc_in = pipe->dsc;
      if(piece->resolve) piece->resolve(piece, &piece->dsc_in);
      plan->input_cst = module->input_colorspace(module, pipe, piece);
      plan->format = piece->dsc_in;
      module->output_format(module, pipe, piece, &plan->format);
      plan->bpp = dt_iop_buffer_dsc_to_bpp(&plan->format);
      plan->blend_cst = _transform_for_blend(module, piece)
        ? dt_develop_blend_colorspace(piece, plan->format.cst) : IOP_CS_NONE;
      pipe->dsc = plan->format;
      if(plan->blend_cst != IOP_CS_NONE) pipe->dsc.cst = plan->blend_cst;

      plan->operation = dt_hash(piece->params_hash, piece->resolved, piece->resolved_size);
      hash = dt_hash(hash, &piece->hash, sizeof(piece->hash));
      hash = dt_hash(hash, &piece->multi_priority, sizeof(piece->multi_priority));
      hash = dt_hash(hash, piece->resolved, piece->resolved_size);
      if(plan->display)
      {
        plan->operation = dt_hash(plan->operation, &plan->display, sizeof(plan->display));
        hash = dt_hash(hash, &plan->display, sizeof(plan->display));
      }
      // a crop can change an upstream statistic even for the same visible window
      if(request && piece->region == DT_DEV_REGION_WHOLE)
      {
        const dt_iop_roi_t *const in = &piece->processed_roi_in;
        plan->operation = dt_hash(plan->operation, in, sizeof(*in));
        hash = dt_hash(hash, in, sizeof(*in));
      }
      if(request && piece == pipe->detail_source)
        hash = dt_hash(hash, piece->detail_roi, sizeof(*piece->detail_roi));
      hash = _hash_forms(piece, hash);
      const dt_dev_blend_view_t *const view = &plan->blend_view;
      if(view->mask || view->raster || view->suppress)
        hash = dt_hash(hash, view, sizeof(*view));

      if(colorout)
      {
        hash = dt_hash(hash, &pipe->output_profile_info, sizeof(pipe->output_profile_info));
        hash = dt_hash(hash, &pipe->colorout_encoding, sizeof(pipe->colorout_encoding));
        hash = dt_hash(hash, &pipe->colorout_request, sizeof(pipe->colorout_request));
        const dt_color_encoding_t *const device = &pipe->output.device;
        hash = dt_hash(hash, &device->type, sizeof(device->type));
        hash = dt_hash(hash, &device->profile, sizeof(device->profile));
        hash = dt_hash(hash, &device->intent, sizeof(device->intent));
      }

      if(plan->distort_mask)
      {
        geometry = dt_hash(geometry, &hash, sizeof(hash));
        geometry = dt_hash(geometry, &piece->processed_roi_in, sizeof(piece->processed_roi_in));
        geometry = dt_hash(geometry, &piece->processed_roi_out, sizeof(piece->processed_roi_out));
      }
      plan->picker = dt_pipe_is_preview(pipe) && module == picker;
      plan->readout = dev->gui_attached
        && ((dt_pipe_is_full(pipe) && (piece->readout_source == DT_DEV_READOUT_FULL
                                       || piece->readout_source == DT_DEV_READOUT_FULL_IMAGE))
            || (dt_pipe_is_preview(pipe) && (piece->readout_source == DT_DEV_READOUT_PREVIEW
                                            || piece->readout_source == DT_DEV_READOUT_PREVIEW_INPUT)));
      plan->preview_histogram = dt_pipe_is_preview(pipe) && dev->gui_attached
        && piece->histogram_domain == DT_DEV_HISTOGRAM_PREVIEW;
    }
    plan->output = hash;
    plan->geometry = geometry;
  }
  return last;
}

dt_dev_pixelpipe_iop_t *dt_dev_pixelpipe_plan(dt_dev_pixelpipe_t *pipe,
                                              const dt_develop_t *dev,
                                              const dt_iop_module_t *picker)
{
  return _plan_request(pipe, dev, NULL, picker);
}

static dt_hash_t _region_hash(const dt_dev_pixelpipe_t *pipe, dt_hash_t hash,
                              const dt_iop_roi_t *roi)
{
  if(!roi) return hash;
  hash = dt_hash(hash, &pipe->plan_device, sizeof(pipe->plan_device));
  hash = dt_hash(hash, &pipe->type, sizeof(pipe->type));
  hash = dt_hash(hash, &pipe->want_detail_mask, sizeof(pipe->want_detail_mask));
  hash = dt_hash(hash, &pipe->view.late_scaling, sizeof(pipe->view.late_scaling));
  return dt_hash(hash, roi, sizeof(*roi));
}

// look up a value without reserving a cache line. Both picker inputs
// stay borrowed until the reduction finishes, before image execution
static float *_retained(dt_dev_pixelpipe_t *pipe, const dt_dev_pixelpipe_iop_t *piece,
                        const dt_iop_roi_t *roi, dt_iop_buffer_dsc_t *format)
{
  if(!piece)
  {
    _source_format(pipe, format);
    if(roi->x == 0 && roi->y == 0 && roi->width == pipe->iwidth && roi->height == pipe->iheight
       && roi->scale == 1.f && dt_check_aligned(pipe->input)) return pipe->input;
  }
  const size_t bpp = piece ? piece->plan.bpp : dt_iop_buffer_dsc_to_bpp(format);
  const dt_hash_t hash = _region_hash(pipe, piece ? piece->plan.output : pipe->source_key, roi);
  return dt_dev_pixelpipe_cache_peek(pipe, hash, bpp * roi->width * roi->height, format);
}

static gboolean _pick_output(const dt_dev_pixelpipe_iop_t *piece, const dt_dev_observations_t *obs)
{
  return piece->plan.picker && obs->request->samples[0].pick_output;
}

static gboolean _observe_retained(dt_dev_pixelpipe_iop_t *piece, dt_dev_observations_t *obs)
{
  const gboolean histogram = piece->plan.preview_histogram
    && piece->histogram_hash != _histogram_key(piece);
  if(!piece->plan.picker && !histogram) return TRUE;

  dt_dev_pixelpipe_t *const pipe = piece->pipe;
  const dt_iop_roi_t *const in = &piece->processed_roi_in;
  const dt_iop_roi_t *const out = &piece->processed_roi_out;
  const gboolean blend = piece->plan.blend_cst != IOP_CS_NONE;
  dt_iop_buffer_dsc_t before, after = { 0 };
  const float *output = NULL;
  if(_pick_output(piece, obs))
  {
    // the cached image includes blending. The picker samples before it
    if(blend) return FALSE;
    output = _retained(pipe, piece, out, &after);
    if(!output) return FALSE;
  }
  float *const input = _retained(pipe, piece->plan.previous, in, &before);
  if(!input) return FALSE;
  dt_iop_colorspace_type_t space = before.cst;
  float *pixels = _convert_host(piece, input, input, in, &space, piece->plan.input_cst);
  if(!pixels) return FALSE;
  if(histogram)
  {
    int histogram_device;
    if(!_collect_histogram(piece, pixels, in, &histogram_device, DT_DEVICE_CPU, NULL, 0))
    {
      if(input != pixels) dt_free_align(pixels);
      return FALSE;
    }
  }
  if(piece->plan.picker)
  {
    if(blend)
    {
      pixels = _convert_host(piece, input, pixels, in, &space, piece->plan.blend_cst);
      if(!pixels) return FALSE;
    }
    _pick(obs, piece, &before, pixels, in, space, PIXELPIPE_PICKER_INPUT, obs->input, DT_DEVICE_CPU, NULL, 0);
    _pick(obs, piece, &after, output, out, after.cst, PIXELPIPE_PICKER_OUTPUT, obs->output, DT_DEVICE_CPU, NULL, 0);
    obs->picked = TRUE;
  }
  if(input != pixels) dt_free_align(pixels);
  return TRUE;
}

static gboolean _missing_raster(const dt_dev_pixelpipe_iop_t *piece)
{
  for(const GSList *id = piece->plan.raster_ids; id; id = id->next)
    if(!g_hash_table_contains(piece->raster_masks, id->data)) return TRUE;
  return FALSE;
}

// only a declared spatial contract permits a change of rectangle. A
// window starts a grid at an exact upstream region (including its borders).
// A point operation propagates that grid through a fixed translation
static dt_hash_t _grid_key(const dt_dev_pixelpipe_iop_t *piece)
{
  const dt_dev_pixelpipe_t *const pipe = piece->pipe;
  const dt_iop_roi_t *const in = &piece->processed_roi_in;
  const dt_iop_roi_t *const out = &piece->processed_roi_out;
  if(piece->region == DT_DEV_REGION_EXACT || !dt_pipe_is_canvas(pipe)
     || pipe->want_detail_mask || piece->plan.blend_cst != IOP_CS_NONE
     || piece->plan.bpp != 4 * sizeof(float) || in->scale != 1.f || out->scale != 1.f
     || out->width <= 0 || out->height <= 0
     || in->x < 0 || in->y < 0 || out->x < 0 || out->y < 0
     || out->width > piece->buf_out.width - out->x || out->height > piece->buf_out.height - out->y
     || in->width > piece->buf_in.width - in->x || in->height > piece->buf_in.height - in->y)
    return DT_INVALID_HASH;
  dt_hash_t grid;
  dt_iop_roi_t mapping = { .scale = out->scale };
  if(piece->region == DT_DEV_REGION_WINDOW || piece->region == DT_DEV_REGION_WHOLE)
    grid = dt_dev_pixelpipe_piece_hash(piece, in, FALSE);
  else
  {
    if(in->width != out->width || in->height != out->height) return DT_INVALID_HASH;
    grid = piece->plan.previous ? piece->plan.previous->reuse.grid : pipe->source_key;
    if(grid == DT_INVALID_HASH) return DT_INVALID_HASH;
    mapping.x = in->x - out->x;
    mapping.y = in->y - out->y;
  }
  const dt_hash_t result = dt_hash(grid, &piece->plan.output, sizeof(piece->plan.output));
  return _region_hash(pipe, result, &mapping);
}

// retained pixels may satisfy an observation, but they never change the plan
static void _prepare_reuse(dt_dev_pixelpipe_t *pipe, dt_dev_observations_t *obs)
{
  const dt_iop_module_t *const edit = obs && obs->request->module ? obs->request->module
    : pipe->edit ? pipe->edit->module : pipe->view.focus;
  const dt_dev_pixelpipe_iop_t *const details = pipe->detail_source;
  if(pipe->scharr.data && (!details || pipe->nocache
     || pipe->scharr.hash != dt_dev_pixelpipe_piece_hash(details, details->detail_roi, TRUE)))
    dt_dev_clear_scharr_mask(pipe);

  dt_dev_pixelpipe_iop_t *edit_input = NULL;
  dt_dev_pixelpipe_iop_t *picker_output = NULL;
  dt_dev_pixelpipe_iop_t *navigation = NULL;
  gboolean rebuild = pipe->nocache;
  for(GList *n = pipe->nodes; n; n = n->next)
  {
    dt_dev_pixelpipe_iop_t *const p = n->data;
    p->reuse = (dt_dev_pixelpipe_reuse_t){ 0 };
    if(p->readout && (!p->plan.readout || pipe->nocache
       || p->readout->hash != dt_dev_pixelpipe_piece_hash(p, &p->processed_roi_out, TRUE)))
      g_clear_pointer(&p->readout, dt_dev_readout_free);
    if((p->plan.readout && !p->readout) || (p == details && !pipe->scharr.data))
      rebuild = TRUE;
    // toggling a module off still leaves its predecessor useful for the next edit
    if(p->module == edit) edit_input = p->plan.previous;
    if(p->plan.active)
    {
      p->reuse.grid = _grid_key(p);
      if(_pick_output(p, obs) && p->plan.blend_cst == IOP_CS_NONE)
        picker_output = p;
      if(p->region == DT_DEV_REGION_WINDOW || p->region == DT_DEV_REGION_WHOLE)
        navigation = p->plan.previous;
    }
    if((!p->plan.raster_ids && !pipe->store_all_raster_masks) || !dt_dev_pixelpipe_writes_raster(p))
    {
      if(p->raster_bytes) _discard_rasters(p);
    }
    else
    {
      const dt_hash_t expected = dt_dev_pixelpipe_piece_hash(p, &p->processed_roi_out, TRUE);
      if(p->raster_hash != expected) _discard_rasters(p);
      rebuild = rebuild || pipe->store_all_raster_masks || _missing_raster(p);
    }
    // an overlay also reports whether the mask was empty
    if(p->plan.blend_view.mask || p->plan.blend_view.raster) rebuild = TRUE;
    if(!rebuild && obs && p->plan.active)
      rebuild = _query(obs, p->module) || !_observe_retained(p, obs);
    p->reuse.rebuild = rebuild;
  }

  if(dt_pipe_is_screen(pipe) && !dt_pipe_is_fast(pipe) && !pipe->nocache)
    _retain_inputs(pipe, edit_input, picker_output ? picker_output : navigation);
}

// GTK has its own copy of the histograms by now. Export layers and
// preview hover still need their source planes after publication
static void _finish_auxiliary(dt_dev_pixelpipe_t *pipe, const gboolean complete)
{
  const size_t limit = _cache_limit(pipe);
  const gboolean discard = !complete || pipe->mask_display;
  if(!discard && !pipe->nocache && pipe->mask_cache_size + pipe->mask_distort_buf_size[0]
                  + pipe->mask_distort_buf_size[1] <= limit)
    return;

  // a two-slot render can still supply an analysis to GTK. Only the
  // suffix computed with a missing input has no valid analysis key
  gboolean missing_input = FALSE;
  if(discard || pipe->nocache) dt_dev_clear_scharr_mask(pipe);
  _free_distort_bufs(pipe);
  for(GList *n = pipe->nodes; n; n = n->next)
  {
    dt_dev_pixelpipe_iop_t *const p = n->data;
    _clear_piece_mask_caches(p);
    if(discard || pipe->nocache)
    {
      p->histogram_hash = DT_INVALID_HASH;
      g_clear_pointer(&p->readout, dt_dev_readout_free);
    }
    if(discard || missing_input) p->analysis_hash = DT_INVALID_HASH;
    if(_missing_raster(p)) missing_input = TRUE;
    if(discard || (!dt_pipe_is_preview(pipe) && !pipe->store_all_raster_masks))
      _discard_rasters(p);
  }
}

static inline gboolean _dev_pixelpipe_early_exit(const dt_develop_t *dev,
                                                 const dt_dev_pixelpipe_t *pipe)
{
  // sched_yield() doesn't make sense on current multicore systems any longer
  return (dev && dev->gui_leaving)
      || (dt_pipe_is_full(pipe) && pipe->changed == DT_DEV_PIPE_ZOOMED)
      || (dt_pipe_is_preview2(pipe) && pipe->changed == DT_DEV_PIPE_ZOOMED)
      || (dt_pipe_is_full(pipe) && dev->image_force_reload)
      || (dt_pipe_is_preview(pipe) && pipe->loading)
      || (dt_pipe_is_preview2(pipe) && pipe->loading)
      || (pipe->changed != DT_DEV_PIPE_UNCHANGED && pipe->changed != DT_DEV_PIPE_ZOOMED);
}

// host storage belongs to the source or the pipe. A device result owns
// the only current copy until readback
typedef struct dt_pipe_pixels_t
{
  void *host;
  void *device;
  dt_iop_buffer_dsc_t format;
} dt_pipe_pixels_t;

static gboolean _read_source(dt_dev_pixelpipe_t *pipe, const dt_iop_roi_t *roi_out, void **output)
{
  _source_format(pipe, &pipe->dsc);
  const size_t bpp = dt_iop_buffer_dsc_to_bpp(&pipe->dsc);
  const size_t bufsize = bpp * roi_out->width * roi_out->height;
  const dt_hash_t hash = _region_hash(pipe, pipe->source_key, roi_out);
  if(dt_dev_pixelpipe_cache_read(pipe, NULL, hash, bufsize, output)) return FALSE;

  dt_iop_roi_t roi_in = *roi_out;
  // import input array with given scale and roi
  dt_times_t start;
  dt_get_perf_times(&start);

  const gboolean aligned_input = dt_check_aligned(pipe->input);

  // we're looking for the full buffer
  if(roi_out->scale == 1.0f
     && roi_out->x == 0 && roi_out->y == 0
     && pipe->iwidth == roi_out->width
     && pipe->iheight == roi_out->height
     && aligned_input)
  {
    *output = pipe->input;
    dt_print_pipe(DT_DEBUG_PIPE,
                  "pipe data: full",
                  pipe, NULL, DT_DEVICE_NONE, &roi_in, roi_out);
  }
  else
  {
    if(!dt_dev_pixelpipe_cache_reserve(pipe, NULL, hash, bufsize, output))
      return TRUE;
    if(roi_in.scale == 1.0f)
    {
      /*  fast branch for 1:1 pixel copies. Supports all type of files via bpp.
          We make sure that we
          - don't have negative roi_in shifts
          - don't take data from input if not provided to avoid out of bounds
          - fill all data not available from input by zeros
      */
      const int in_x = MAX(roi_in.x, 0);
      const int in_y = MAX(roi_in.y, 0);
      const gboolean wd_fit = roi_out->width <= (pipe->iwidth - in_x);
      const gboolean ht_fit = roi_out->height <= (pipe->iheight - in_y);

      const size_t cp_width = bpp * MAX(0, MIN(roi_out->width, pipe->iwidth - in_x));
      const size_t o_width = bpp * roi_out->width;

      // provide this for correct log reporting
      dt_iop_roi_t roi = roi_in;
      roi.width = pipe->iwidth;
      roi.height = pipe->iheight;
      dt_print_pipe(DT_DEBUG_PIPE,
                    "pixelpipe data 1:1 copy",
                    pipe, NULL, DT_DEVICE_NONE, &roi, roi_out, "%s%s%sbpp=%lu",
                    wd_fit ? "" : "expand line, ",
                    ht_fit ? "" : "expand row, ",
                    aligned_input ? "" : "non-aligned input ", bpp);
      DT_OMP_FOR()
      for(int row = 0; row < roi_out->height; row++)
      {
        uint8_t *out = (uint8_t*)*output + bpp * row * roi_out->width;
        if((row + in_y) < pipe->iheight)
        {
          memcpy(out, ((uint8_t*)pipe->input) + bpp * (in_x + (in_y + row) * pipe->iwidth), cp_width);
          if(!wd_fit) // fill up remaining data in this line with zero
            memset(out + cp_width, 0, o_width - cp_width);
        }
        else // we don't have data for this line so fill with zero
          memset(out, 0, o_width);
      }
    }
    else
    {
      roi_in.x /= roi_out->scale;
      roi_in.y /= roi_out->scale;
      roi_in.width = pipe->iwidth;
      roi_in.height = pipe->iheight;
      roi_in.scale = 1.0f;
      const gboolean valid_bpp = (bpp == 4 * sizeof(float));
      const gboolean gamma = pipe->image.colorspace != DT_IMAGE_COLORSPACE_NONE;
#ifdef HAVE_OPENCL
      const size_t in_size = bpp * roi_in.width * roi_in.height * (gamma ? 3 : 2);
      const size_t out_size = bpp * roi_out->width * roi_out->height * (gamma ? 2 : 1);
      const gboolean cl_scale_possible = ((in_size + out_size) < dt_opencl_get_device_available(pipe->devid))
                                          && roi_out->width < roi_in.width
                                          && roi_out->height < roi_in.height;
#else
      const gboolean cl_scale_possible = FALSE;
#endif
      dt_print_pipe(DT_DEBUG_PIPE,
                    "pipe data: clip&zoom",
                    pipe, NULL, pipe->devid, &roi_in, roi_out, "%s%s%s%s",
                    valid_bpp ? "" : "requires 4 floats data ",
                    aligned_input ? "" : "non-aligned input buffer ",
                    cl_scale_possible ? "OpenCL scaling " : "",
                    gamma ? "gamma corrected" : "");

      if(valid_bpp && aligned_input)
      {
#ifdef HAVE_OPENCL
        gboolean done = FALSE;
        if(cl_scale_possible)
        {
          cl_mem clin = dt_opencl_copy_host_to_image(pipe->devid, pipe->input, roi_in.width, roi_in.height, bpp);
          cl_mem clout = dt_opencl_alloc_device(pipe->devid, roi_out->width, roi_out->height, bpp);
          cl_mem cltin = gamma ? dt_opencl_alloc_device(pipe->devid, roi_in.width, roi_in.height, bpp) : clin;
          cl_mem cltout = gamma ? dt_opencl_alloc_device(pipe->devid, roi_out->width, roi_out->height, bpp) : clout;
          if(clin && clout && cltin && cltout)
          {
            cl_int err = CL_SUCCESS;
            if(gamma)
              err = dt_opencl_enqueue_kernel_2d_args(pipe->devid, darktable.opencl->colorspaces->kernel_colorspaces_gamma, roi_in.width, roi_in.height,
                      CLARG(clin), CLARG(cltin), CLARG(roi_in.width), CLARG(roi_in.height), CLARGFLOAT(2.4f));
            if(err == CL_SUCCESS)
              err = dt_iop_clip_and_zoom_cl(pipe->devid, gamma ? cltout : clout, gamma ? cltin : clin, roi_out, &roi_in);

            if(err == CL_SUCCESS && gamma)
              err = dt_opencl_enqueue_kernel_2d_args(pipe->devid, darktable.opencl->colorspaces->kernel_colorspaces_gamma, roi_out->width, roi_out->height,
                  CLARG(cltout), CLARG(clout), CLARG(roi_out->width), CLARG(roi_out->height), CLARGFLOAT(0.41666666666666666667f));

            if(err == CL_SUCCESS)
              err = _copy_image_to_host_err(pipe->devid, *output, clout, roi_out->width, roi_out->height, bpp, "copy back gamma corrected");
            if(err == CL_SUCCESS)
              done = TRUE;
            else
              dt_print(DT_DEBUG_PIPE | DT_DEBUG_OPENCL, "OpenCL pipe data: clip&zoom failed");
          }
          if(clin != cltin) dt_opencl_release_mem_object(cltin);
          if(clout != cltout) dt_opencl_release_mem_object(cltout);
          dt_opencl_release_mem_object(clin);
          dt_opencl_release_mem_object(clout);
        }

        if(!done)
          dt_iop_clip_and_zoom(*output, pipe->input, roi_out, &roi_in, gamma);
#else
       dt_iop_clip_and_zoom(*output, pipe->input, roi_out, &roi_in, gamma);
#endif
      }
      else
      {
        memset(*output, 0, (size_t)roi_out->width * roi_out->height * bpp);
        if(!aligned_input)
        {
          dt_print_pipe(DT_DEBUG_ALWAYS,
                        "fatal input misalignment",
                        pipe, NULL, DT_DEVICE_NONE, &roi_in, roi_out,
                        "non-aligned IN=%p", pipe->input);
          dt_control_log(_("fatal input misalignment, please report on GitHub\n"));
        }
        if(!valid_bpp)
          dt_print_pipe(DT_DEBUG_ALWAYS,
                        "invalid input bpp",
                        pipe, NULL, DT_DEVICE_NONE, &roi_in, roi_out,
                        "bpp=%d", (int)bpp);
      }
    }
  }

  dt_show_times_f(&start, "[dev_pixelpipe]",
                  "initing base buffer [%s]", dt_dev_pixelpipe_type_to_str(pipe->type));

  return FALSE;
}

static dt_hash_t _image_key(const dt_dev_pixelpipe_iop_t *piece)
{
  // gamma also supplies the proofed pixels for the requested readouts
  if(dt_pipe_is_preview(piece->pipe) && dt_iop_module_is_gamma(piece->module)) return DT_INVALID_HASH;
  return dt_dev_pixelpipe_piece_hash(piece, &piece->processed_roi_out, TRUE);
}

typedef enum dt_pipe_kernel_t
{
  DT_PIPE_CPU,
  DT_PIPE_CPU_TILED,
  DT_PIPE_CL,
  DT_PIPE_CL_TILED,
  DT_PIPE_CL_HOST_TILES
} dt_pipe_kernel_t;

static dt_develop_tiling_t _requirements(dt_dev_pixelpipe_iop_t *piece)
{
  dt_iop_module_t *const module = piece->module;
  const dt_iop_roi_t *const in = &piece->processed_roi_in;
  const dt_iop_roi_t *const out = &piece->processed_roi_out;
  dt_develop_tiling_t t = { .factor_cl = -1.f, .maxbuf_cl = -1.f };
  module->tiling_callback(module, piece, in, out, &t);
  if(t.factor_cl < 0.f) t.factor_cl = t.factor;
  if(t.maxbuf_cl < 0.f) t.maxbuf_cl = t.maxbuf;
  if(piece->plan.blend_cst != IOP_CS_NONE)
  {
    dt_develop_tiling_t blend = { 0 };
    tiling_callback_blendop(module, piece, in, out, &blend);
    t.factor = MAX(t.factor, blend.factor);
    t.factor_cl = MAX(t.factor_cl, blend.factor_cl);
    t.maxbuf = MAX(t.maxbuf, blend.maxbuf);
    t.maxbuf_cl = MAX(t.maxbuf_cl, blend.maxbuf_cl);
    t.overhead = MAX(t.overhead, blend.overhead);
    t.overlap = MAX(t.overlap, blend.overlap);
  }
  assert(t.factor > 0.f && t.factor_cl > 0.f);
  return t;
}

static dt_pipe_kernel_t _host_kernel(const dt_dev_pixelpipe_iop_t *piece,
                                     const dt_develop_tiling_t *t)
{
  const dt_iop_roi_t *const in = &piece->processed_roi_in;
  const dt_iop_roi_t *const out = &piece->processed_roi_out;
  const size_t bpp = MAX(dt_iop_buffer_dsc_to_bpp(&piece->dsc_in), piece->plan.bpp);
  if(_piece_may_tile(piece)
     && !dt_tiling_piece_fits_host_memory(piece, MAX(in->width, out->width),
                                         MAX(in->height, out->height), bpp, t->factor, t->overhead))
    return DT_PIPE_CPU_TILED;
  return DT_PIPE_CPU;
}

#ifdef HAVE_OPENCL
static gboolean _fits_image(const dt_opencl_device_t *device, const dt_iop_roi_t *roi, const size_t bpp)
{
  return roi->width <= device->max_image_width && roi->height <= device->max_image_height
      && bpp * roi->width * roi->height <= device->used_available;
}

static dt_pipe_kernel_t _device_kernel(const dt_dev_pixelpipe_iop_t *piece,
                                       const dt_pipe_pixels_t *input, const dt_develop_tiling_t *t)
{
  const dt_dev_pixelpipe_t *const pipe = piece->pipe;
  const dt_iop_module_t *const module = piece->module;
  if(!_opencl_pipe_isok(pipe) || !module->process_cl || !piece->process_cl_ready
     || (dt_pipe_is_preview(pipe) && (module->flags() & IOP_FLAGS_PREVIEW_NON_OPENCL))
     || _avoid_cl_module(piece))
    return _host_kernel(piece, t);

  const dt_iop_roi_t *const in = &piece->processed_roi_in;
  const dt_iop_roi_t *const out = &piece->processed_roi_out;
  const dt_opencl_device_t *const device = &darktable.opencl->dev[pipe->devid];
  const size_t in_bpp = dt_iop_buffer_dsc_to_bpp(&piece->dsc_in);
  const dt_develop_blend_params_t *const blend = piece->blendop_data;
  const dt_iop_order_iccprofile_info_t *const profile = piece->plan.profile;
  if(!_fits_image(device, in, in_bpp) || !_fits_image(device, out, piece->plan.bpp)
     || (blend && (blend->mask_mode & DEVELOP_MASK_ENABLED) && blend->blend_cst == DEVELOP_BLEND_CS_RGB_SCENE
         && profile && !dt_is_valid_colormatrix(profile->matrix_in[0][0])))
    return _host_kernel(piece, t);

  // cropping an already resident host image avoids uploading the full sensor
  if(!input->device && out->scale >= 1.f && dt_iop_module_is(module, "demosaicscale"))
    return _host_kernel(piece, t);

  const dt_iop_colorspace_type_t space = piece->plan.input_cst;
  const gboolean convert = space != input->format.cst
    || (piece->plan.blend_cst != IOP_CS_NONE && space != piece->plan.blend_cst);
  const dt_opencl_tilemode_t fit = dt_opencl_image_fits_device(pipe->devid, in->width, in->height,
    in_bpp, piece->plan.bpp, t->factor_cl + (convert ? 1.f : 0.f), t->factor, t->overhead, t->overlap);
  if(fit == DT_OPENCL_NO_TILING) return DT_PIPE_CL;
  if(fit == DT_OPENCL_FALLBACK || !_piece_may_tile(piece)) return _host_kernel(piece, t);
  if(fit == DT_OPENCL_FAST_TILING && !memcmp(in, out, sizeof(*in))
     && !(module->flags() & (IOP_FLAGS_WRITE_RASTER | IOP_FLAGS_WRITE_DETAILS | IOP_FLAGS_TILING_FULL_ROI)))
    return DT_PIPE_CL_TILED;
  return DT_PIPE_CL_HOST_TILES;
}

static gboolean _readback(dt_dev_pixelpipe_t *pipe, const dt_pipe_pixels_t *image,
                          const dt_iop_roi_t *roi)
{
  if(_copy_image_to_host_err(pipe->devid, image->host, image->device, roi->width, roi->height,
                             dt_iop_buffer_dsc_to_bpp(&image->format), "readback") == CL_SUCCESS)
    return TRUE;
  pipe->opencl_error = TRUE;
  return FALSE;
}
#endif

static void *_data(const dt_pipe_pixels_t *image)
{
  return image->device ? image->device : image->host;
}

// the original input stays readable for a retry. Only a temporary conversion
// or the freshly computed output may be replaced
static gboolean _convert(dt_dev_pixelpipe_iop_t *piece, const dt_pipe_pixels_t *source,
                         dt_pipe_pixels_t *image, const dt_iop_roi_t *roi,
                         const dt_iop_colorspace_type_t target)
{
  dt_iop_colorspace_type_t *const space = &image->format.cst;
  if(*space == target || *space == IOP_CS_RAW || target == IOP_CS_RAW) return TRUE;
#ifdef HAVE_OPENCL
  if(image->device)
  {
    const int devid = piece->pipe->devid;
    cl_mem converted = dt_opencl_alloc_device(devid, roi->width, roi->height, 4 * sizeof(float));
    if(!converted) return FALSE;
    if(!dt_ioppr_transform_image_colorspace_cl(piece->module, devid, image->device, converted,
      roi->width, roi->height, *space, target, space, dt_ioppr_get_pipe_work_profile_info(piece->pipe)))
    {
      dt_opencl_release_mem_object(converted);
      return FALSE;
    }
    if(image->device != source->device) dt_opencl_release_mem_object(image->device);
    image->device = converted;
    return TRUE;
  }
#endif
  float *const converted = _convert_host(piece, source->host, image->host, roi, space, target);
  if(!converted) return FALSE;
  image->host = converted;
  return TRUE;
}

static gboolean _finish_operation(dt_dev_pixelpipe_iop_t *piece, const dt_pipe_pixels_t *source,
                                  dt_pipe_pixels_t *input, dt_pipe_pixels_t *output,
                                  dt_dev_observations_t *obs)
{
  dt_dev_pixelpipe_t *const pipe = piece->pipe;
  dt_iop_module_t *const module = piece->module;
  const dt_iop_roi_t *const in = &piece->processed_roi_in;
  const dt_iop_roi_t *const out = &piece->processed_roi_out;
  const dt_iop_colorspace_type_t blend = piece->plan.blend_cst;
  const gboolean picking = piece->plan.picker && !obs->picked;
  const int devid = input->device ? pipe->devid : DT_DEVICE_CPU;
  const size_t bytes = _planned_bytes(piece);

  // module pickers sample the operation before the mask is applied
  if(picking && (blend == IOP_CS_NONE || input->format.cst == blend))
    _pick_module(obs, piece, _data(input), _data(output), in, out,
                 input->format.cst, output->format.cst, devid, output->host, bytes);
  if(blend != IOP_CS_NONE)
  {
    if(!_convert(piece, source, input, in, blend) || !_convert(piece, source, output, out, blend))
      return FALSE;
    if(picking && !obs->picked)
      _pick_module(obs, piece, _data(input), _data(output), in, out,
                   input->format.cst, output->format.cst, devid, output->host, bytes);
  }

  if(!_piece_wants_blending(piece)) return TRUE;
#ifdef HAVE_OPENCL
  if(output->device)
    return dt_develop_blend_process_cl(module, piece, input->device, output->device, in, out)
      && !piece->process_failed;
#endif
  dt_develop_blend_process(module, piece, input->host, output->host, in, out);
  return !piece->process_failed;
}

#ifdef HAVE_OPENCL
static void _check_device_result(dt_dev_pixelpipe_iop_t *piece, const dt_pipe_pixels_t *input,
                                 dt_pipe_pixels_t *output)
{
  dt_dev_pixelpipe_t *const pipe = piece->pipe;
  dt_iop_module_t *const module = piece->module;
  if(!_is_debug_pipe(pipe) || dt_pipe_mask_display(pipe)
     || ((module->flags() & IOP_FLAGS_HIDDEN) && !(darktable.unmuted & DT_DEBUG_VERBOSE)))
    return;
  if(output->device && darktable.dump_pfm_pipe)
    dt_opencl_dump_pipe_pfm(module->op, pipe->devid, output->device,
                            FALSE, dt_dev_pixelpipe_type_to_str(pipe->type));
  if(!darktable.dump_diff_pipe && !darktable.cldiff_stats) return;

  const dt_iop_roi_t *const in = &piece->processed_roi_in;
  const dt_iop_roi_t *const out = &piece->processed_roi_out;
  const int in_bpp = dt_iop_buffer_dsc_to_bpp(&piece->dsc_in);
  const int channels = piece->plan.format.channels;
  gboolean do_diffstat, do_dumpfile;
  if(!_want_diff_against_cpu(module, in_bpp, channels, &do_diffstat, &do_dumpfile)) return;

  const gboolean visualize = do_diffstat && dt_pipe_is_full(pipe) && dt_pipe_has_focus(piece);
  const size_t nfloats = _planned_bytes(piece) / sizeof(float);
  float *const result = dt_alloc_align_float(nfloats);
  if(!result) return;
  void *const src = input->device ? dt_alloc_aligned((size_t)in->width * in->height * in_bpp) : input->host;
  if(output->device)
  {
    if(!src || dt_opencl_copy_image_to_host(pipe->devid, result, output->device,
                      out->width, out->height, piece->plan.bpp) != CL_SUCCESS
            || dt_opencl_copy_image_to_host(pipe->devid, src, input->device,
                      in->width, in->height, in_bpp) != CL_SUCCESS)
      goto cleanup;
  }
  else
    dt_iop_image_copy(result, output->host, nfloats);
  dt_dev_prepare_piece_cfa(piece, in);
  _diff_against_cpu(pipe, module, piece, src, result, out, in, in_bpp, channels, output->format.cst,
                    visualize, do_diffstat, do_dumpfile);
  if(visualize)
  {
    if(output->device)
      dt_opencl_write_host_to_image(pipe->devid, result, output->device,
                                    out->width, out->height, piece->plan.bpp);
    else
      dt_iop_image_copy(output->host, result, nfloats);
    pipe->mask_display = DT_DEV_PIXELPIPE_DISPLAY_PASSTHRU;
  }

cleanup:
  if(input->device) dt_free_align(src);
  dt_free_align(result);
}
#endif

static gboolean _run_kernel(dt_dev_pixelpipe_iop_t *piece, const dt_pipe_kernel_t kernel,
                            const dt_develop_tiling_t *tiling, const dt_pipe_pixels_t *input,
                            dt_pipe_pixels_t *output)
{
  dt_iop_module_t *const module = piece->module;
  dt_dev_pixelpipe_t *const pipe = piece->pipe;
  const dt_iop_roi_t *const in = &piece->processed_roi_in;
  const dt_iop_roi_t *const out = &piece->processed_roi_out;
  const size_t in_bpp = dt_iop_buffer_dsc_to_bpp(&piece->dsc_in);
  const size_t bpp = piece->plan.bpp;
  const gboolean benchmark = darktable.bench_module && _is_debug_pipe(pipe)
    && dt_str_commasubstring(darktable.bench_module, module->op);
  const gboolean dump = darktable.dump_pfm_pipe && _is_debug_pipe(pipe);
#ifdef HAVE_OPENCL
  if(kernel == DT_PIPE_CL || kernel == DT_PIPE_CL_TILED || kernel == DT_PIPE_CL_HOST_TILES)
  {
    const int devid = pipe->devid;
    int err;
    if(kernel == DT_PIPE_CL_HOST_TILES)
      err = module->process_tiling_cl(module, piece, input->host, output->host, in, out, in_bpp);
    else
    {
      if(benchmark && kernel == DT_PIPE_CL)
        _opencl_benchmark(pipe, module, piece, input->device, out, in, bpp);
      if(dump && dt_str_commasubstring(darktable.dump_pfm_pipe, module->op))
        dt_opencl_dump_pipe_pfm(module->op, devid, input->device, TRUE, dt_dev_pixelpipe_type_to_str(pipe->type));

      output->device = dt_opencl_alloc_device(devid, out->width, out->height, bpp);
      if(!output->device) return FALSE;
      err = kernel == DT_PIPE_CL
        ? module->process_cl(module, piece, input->device, output->device, in, out)
        : process_tiling_cl_fast(piece, input->device, output->device, in, in_bpp, bpp, tiling);
    }
    if(err != CL_SUCCESS)
    {
      dt_print_pipe(DT_DEBUG_OPENCL, "Error: process", pipe, module, devid, in, out, "%s", cl_errstr(err));
      return FALSE;
    }
    if(piece->process_failed) return FALSE;
    _check_device_result(piece, input, output);
    return !piece->process_failed;
  }
#endif

  if(dump)
    dt_dump_pipe_pfm(module->op, input->host, in->width, in->height, in_bpp,
                     TRUE, dt_dev_pixelpipe_type_to_str(pipe->type));
  if(kernel == DT_PIPE_CPU_TILED)
    module->process_tiling(module, piece, input->host, output->host, in, out, in_bpp);
  else
  {
    if(benchmark) _cpu_benchmark(pipe, module, piece, input->host, output->host, out, in);
    module->process(module, piece, input->host, output->host, in, out);
  }
  if(dump && !piece->process_failed)
  {
    dt_dump_pipe_pfm(module->op, output->host, out->width, out->height, bpp,
                     FALSE, dt_dev_pixelpipe_type_to_str(pipe->type));
    _dump_pipe_pfm_diff(module->op, input->host, in, in_bpp, output->host, out, bpp,
                        dt_dev_pixelpipe_type_to_str(pipe->type));
  }
  return !piece->process_failed;
}

static gboolean _operation(dt_dev_pixelpipe_iop_t *piece, const dt_pipe_kernel_t kernel,
                           const dt_develop_tiling_t *tiling, const dt_pipe_pixels_t *input,
                           dt_pipe_pixels_t *output)
{
  dt_dev_pixelpipe_t *const pipe = piece->pipe;
  const dt_iop_roi_t *const in = &piece->processed_roi_in;
  const dt_iop_roi_t *const out = &piece->processed_roi_out;
  const dt_hash_t key = _piece_fast_blend(piece) ? _bcache_hash(piece, out) : DT_INVALID_HASH;
  float *const cached = _read_fast_blendcache(pipe, key);
  const size_t nfloats = _planned_bytes(piece) / sizeof(float);
  const gboolean tiled = kernel != DT_PIPE_CL && kernel != DT_PIPE_CPU;
  const int devid = kernel == DT_PIPE_CPU || kernel == DT_PIPE_CPU_TILED ? DT_DEVICE_CPU : pipe->devid;
  dt_print_pipe(DT_DEBUG_PIPE, cached ? "from blend cache" : tiled ? "process tiled" : "process",
                pipe, piece->module, devid, in, out, "%s -> %s", dt_iop_colorspace_to_name(input->format.cst),
                dt_iop_colorspace_to_name(output->format.cst));

  if(cached)
  {
#ifdef HAVE_OPENCL
    if(input->device)
    {
      output->device = dt_opencl_copy_host_to_image(devid, cached, out->width, out->height, piece->plan.bpp);
      return output->device != NULL;
    }
#endif
    dt_iop_image_copy(output->host, cached, nfloats);
    return TRUE;
  }

  if(!_run_kernel(piece, kernel, tiling, input, output)) return FALSE;
  if(key == DT_INVALID_HASH || dt_pipe_mask_display(pipe)) return TRUE;
  float *const cache = _get_fast_blendcache(nfloats, key, pipe);
  if(!cache) return TRUE;
#ifdef HAVE_OPENCL
  if(output->device)
    return _copy_image_to_host_err(devid, cache, output->device, out->width, out->height,
                                    piece->plan.bpp, "fast blendcache") == CL_SUCCESS;
#endif
  dt_iop_image_copy(cache, output->host, nfloats);
  return TRUE;
}

static gboolean _observe_pixels(dt_dev_pixelpipe_iop_t *piece, const dt_pipe_pixels_t *image,
                                const gboolean output, dt_dev_observations_t *obs)
{
  if(!obs) return TRUE;
  const gboolean keep = !output && piece->plan.readout && piece->readout_source == DT_DEV_READOUT_PREVIEW_INPUT;
  const dt_preview_query_t *const query = _query(obs, piece->module);
  const gboolean measure = query && query->output == output;
  if(!keep && !measure) return TRUE;

  const dt_iop_roi_t *const roi = output ? &piece->processed_roi_out : &piece->processed_roi_in;
  assert(image->format.datatype == TYPE_FLOAT);
  const size_t count = (size_t)roi->width * roi->height * image->format.channels;
  float *pixels = image->host;
  if(keep || image->device)
  {
    pixels = dt_alloc_align_float(count);
    if(!pixels) return FALSE;
#ifdef HAVE_OPENCL
    if(image->device)
    {
      const int err = _copy_image_to_host_err(piece->pipe->devid, pixels, image->device, roi->width,
                                               roi->height, dt_iop_buffer_dsc_to_bpp(&image->format),
                                               "preview measurement");
      if(err != CL_SUCCESS)
      {
        dt_free_align(pixels);
        return FALSE;
      }
    }
    else
#endif
      dt_iop_image_copy(pixels, image->host, count);
  }

  GBytes *const answer = measure ? query->measure(piece, pixels, query->params, query->request) : NULL;
  if(answer) g_hash_table_replace(obs->answers, (gpointer)query, answer);
  if(keep)
    dt_preview_data_record(piece, pixels, roi->width, roi->height, image->format.channels);
  else if(pixels != image->host)
    dt_free_align(pixels);
  return !measure || answer;
}

static gboolean _evaluate(dt_dev_pixelpipe_iop_t *piece, const dt_pipe_kernel_t kernel,
                          const dt_develop_tiling_t *tiling, const dt_pipe_pixels_t *source,
                          dt_pipe_pixels_t *output, dt_dev_observations_t *obs,
                          int *histogram_device)
{
  dt_pipe_pixels_t input = *source;
  const dt_iop_roi_t *const roi = &piece->processed_roi_in;
  dt_dev_pixelpipe_t *const pipe = piece->pipe;
  piece->process_failed = FALSE;
  dt_dev_prepare_piece_cfa(piece, roi);
  *histogram_device = DT_DEVICE_NONE;
#ifdef HAVE_OPENCL
  if(kernel == DT_PIPE_CL || kernel == DT_PIPE_CL_TILED)
  {
    if(!input.device)
    {
      input.device = dt_opencl_copy_host_to_image(pipe->devid, input.host, roi->width, roi->height,
                                                  dt_iop_buffer_dsc_to_bpp(&input.format));
      if(!input.device) return FALSE;
    }
  }
  else
    input.device = NULL;
#endif
  const int device = input.device ? pipe->devid : DT_DEVICE_CPU;
  const gboolean success = _convert(piece, source, &input, roi, piece->plan.input_cst)
    && _collect_histogram(piece, _data(&input), roi, histogram_device, device,
                          output->host, _planned_bytes(piece))
    && _observe_pixels(piece, &input, FALSE, obs)
    && _operation(piece, kernel, tiling, &input, output)
    && _module_pipe_stop(piece, output->host) == DT_DEV_PIXELPIPE_STOP_NO
    && _observe_pixels(piece, output, TRUE, obs)
    && _finish_operation(piece, source, &input, output, obs);
  if(input.host != source->host) dt_free_align(input.host);
  if(input.device != source->device) dt_opencl_release_mem_object(input.device);
  return success;
}

static gboolean _requires_readout(const dt_dev_pixelpipe_iop_t *piece)
{
  return piece->plan.readout
    && (piece->readout_source != DT_DEV_READOUT_FULL_IMAGE || dt_pipe_no_mask_display(piece->pipe));
}

static gboolean _dispatch(dt_dev_pixelpipe_iop_t *piece, dt_pipe_pixels_t *input,
                          dt_pipe_pixels_t *output, dt_dev_observations_t *obs)
{
  dt_dev_pixelpipe_t *const pipe = piece->pipe;
  dt_iop_module_t *const module = piece->module;
  const dt_develop_tiling_t tiling = _requirements(piece);
  dt_times_t start;
  dt_get_perf_times(&start);
  int histogram;
#ifdef HAVE_OPENCL
  dt_pipe_kernel_t kernel = _device_kernel(piece, input, &tiling);
  const dt_iop_roi_t *const in = &piece->processed_roi_in;
  const gboolean device_buffers = kernel == DT_PIPE_CL || kernel == DT_PIPE_CL_TILED;
  const gboolean readback = input->device && (!device_buffers
    || _retain_on_host(pipe, piece->plan.previous, input->host));
  if(readback && !_readback(pipe, input, in)) return FALSE;
  if(!device_buffers && input->device)
  {
    dt_opencl_release_mem_object(input->device);
    input->device = NULL;
  }
  if(kernel != DT_PIPE_CPU && kernel != DT_PIPE_CPU_TILED)
  {
    const dt_dev_pixelpipe_display_mask_t display = pipe->mask_display;
    const gboolean empty = pipe->mask_display_empty;
    const gboolean bypass = pipe->bypass_blendif;
    if(_evaluate(piece, kernel, &tiling, input, output, obs, &histogram)
       && dt_opencl_finish_sync_pipe(pipe->devid, pipe->type))
    {
      if(input->device && !readback)
        dt_dev_pixelpipe_invalidate_cacheline(pipe, input->host, "device only");
    }
    else
    {
      if(pipe->opencl_error || !dt_pipe_processing(pipe)) return FALSE;
      dt_print_pipe(DT_DEBUG_OPENCL | DT_DEBUG_PIPE, "process failure", pipe, module, pipe->devid,
                    in, &piece->processed_roi_out, "retry on CPU");
      dt_opencl_release_mem_object(output->device);
      output->device = NULL;
      if(input->device && !readback && !_readback(pipe, input, in)) return FALSE;
      pipe->mask_display = display;
      pipe->mask_display_empty = empty;
      pipe->bypass_blendif = bypass;
      pipe->bcache_hash = DT_INVALID_HASH;
      _discard_rasters(piece);
      g_clear_pointer(&piece->readout, dt_dev_readout_free);
      if(piece->plan.picker) obs->picked = FALSE;
      piece->histogram_hash = piece->analysis_hash = DT_INVALID_HASH;
      output->format = piece->plan.format;
      kernel = _host_kernel(piece, &tiling);
    }
  }
#else
  const dt_pipe_kernel_t kernel = _host_kernel(piece, &tiling);
#endif
  const gboolean host = kernel == DT_PIPE_CPU || kernel == DT_PIPE_CPU_TILED;
  if(host && !_evaluate(piece, kernel, &tiling, input, output, obs, &histogram)) return FALSE;
  if(_requires_readout(piece) && !piece->readout) return FALSE;

  dt_show_times_f(&start, "[dev_pixelpipe]", "[%s] processed `%s%s' on %s%s%s%s",
    dt_dev_pixelpipe_type_to_str(pipe->type), module->op, dt_iop_get_instance_id(module),
    host ? "CPU" : "GPU", kernel == DT_PIPE_CPU || kernel == DT_PIPE_CL ? "" : " with tiling",
    histogram == DT_DEVICE_NONE ? "" : histogram == DT_DEVICE_CPU
      ? ", collected histogram on CPU" : ", collected histogram on GPU",
    !_piece_wants_blending(piece) ? "" : output->device ? ", blended on GPU" : ", blended on CPU");
  return TRUE;
}

static void _report_range(const dt_dev_pixelpipe_iop_t *piece, const dt_pipe_pixels_t *image)
{
  dt_dev_pixelpipe_t *const pipe = piece->pipe;
  const dt_iop_module_t *const module = piece->module;
  const dt_iop_roi_t roi_in = piece->processed_roi_in;
  const dt_iop_roi_t *const roi_out = &piece->processed_roi_out;
  const size_t bpp = piece->plan.bpp;

  // warn on NaN or infinity
  if((darktable.unmuted & DT_DEBUG_NAN)
      && !dt_iop_module_is_gamma(module)
      && (image->format.datatype == TYPE_FLOAT)
      && (bpp == sizeof(float) || bpp == 4*sizeof(float)))
  {
    gboolean valid_output = TRUE;
    float *analyse = (float *)image->host;
    const int ch = image->format.channels;

#ifdef HAVE_OPENCL
    if(image->device != NULL)
    {
      analyse = dt_alloc_align_float((size_t)roi_out->width * roi_out->height * ch);
      valid_output = analyse && _copy_image_to_host_err(pipe->devid, analyse, image->device, roi_out->width, roi_out->height, bpp, "NaN analysis")
        == CL_SUCCESS;
      if(!valid_output)
        dt_print_pipe(DT_DEBUG_ALWAYS, "invalid NaN analysis", pipe, module, pipe->devid, &roi_in, roi_out);
    }
#endif

    if(valid_output)
    {
      const int m = ch - 1;

      int hasinf = 0;
      int hasnan = 0;
      int ch3 = 0;
      dt_aligned_pixel_t vmin = { FLT_MAX, FLT_MAX, FLT_MAX };
      dt_aligned_pixel_t vmax = { -FLT_MAX, -FLT_MAX, -FLT_MAX };

      DT_OMP_FOR(reduction(+ : hasinf,hasnan,ch3) reduction(max : vmax[0:4]) reduction(min : vmin[0:4]) )
      for(int k = 0; k < ch * roi_out->width * roi_out->height; k++)
      {
        const float f = analyse[k];
        if((k & m) < 3)
        {
          if(dt_isnan(f))
            hasnan = hasnan +1;
          else if(dt_isinf(f))
            hasinf = hasinf +1;
          else
          {
            vmin[k & m] = fminf(f, vmin[k & m]);
            vmax[k & m] = fmaxf(f, vmax[k & m]);
          }
        }
        else if((k & m) == 3)
        {
          if(dt_isnan(f) || dt_isinf(f))
            ch3 = ch3 +1;
        }
      }

      if(ch == 4)
        dt_print_pipe(DT_DEBUG_ALWAYS, hasinf > 0 || hasnan > 0 ? "NaN/INFINITE" : "out range",
          pipe, module, pipe->devid, &roi_in, roi_out,
          "NaNs=%d Infinites=%d ch3=%d min: (%.4f; %.4f; %.4f) max: (%.4f; %.4f; %.4f)",
          hasnan, hasinf, ch3, vmin[0], vmin[1], vmin[2], vmax[0], vmax[1], vmax[2]);
      else
        dt_print_pipe(DT_DEBUG_ALWAYS, hasinf > 0 || hasnan > 0 ? "NaN/INFINITE" : "out range",
          pipe, module, pipe->devid, &roi_in, roi_out,
          "NaNs=%d Infinites=%d min: (%.4f) max: (%.4f)",
          hasnan, hasinf, vmin[0], vmax[0]);
    }
    if(analyse != image->host)
      dt_free_align(analyse);
  }
}

static gboolean _proof_output(dt_dev_pixelpipe_iop_t *piece, const float *input,
                              float *output, dt_preview_readout_t *readout)
{
  dt_dev_pixelpipe_t *const pipe = piece->pipe;
  dt_iop_module_t *const module = piece->module;
  const dt_dev_observations_t *const obs = readout->observations;
  const dt_iop_roi_t roi_in = piece->processed_roi_in;
  // gamma is the last host stage. Keep delivery separations out of RGB
  // modules, and measure the same device samples that produced the proof
  const gboolean measure = obs && !module->dev->gui_leaving;
  const gboolean pick = measure && obs->request->count;
  const size_t npixels = (size_t)roi_in.width * roi_in.height;
  const dt_color_device_t *device = &pipe->resolved_proof.device;
  float *inks = NULL;
  float *scratch = NULL;
  float *pixels = output;
  if(measure && pipe->mask_display)
  {
    scratch = dt_alloc_align_float(4 * npixels);
    if(!scratch) return TRUE;
    if(pipe->output_clip) dt_dev_pixelpipe_clip_output(scratch, input, npixels);
    else memcpy(scratch, input, 4 * npixels * sizeof(float));
    pixels = scratch;
  }
  if((device->profile || pipe->resolved_proof.rgb_bits) && (!pipe->mask_display || measure))
  {
    if(pick && device->profile && cmsGetColorSpace(device->profile) == cmsSigCmykData)
      inks = dt_alloc_align_float(4 * npixels);
    if(!dt_color_proof_apply(&pipe->resolved_proof, &pipe->output_encoding, pipe->view_encoding.profile,
                              pixels, inks, npixels))
    {
      dt_free_align(inks);
      dt_free_align(scratch);
      dt_control_log(_("cannot simulate the selected device"));
      return TRUE;
    }
  }
  if(measure)
  {
    readout->piece = piece;
    readout->roi = roi_in;
    readout->pixels = pixels;
    readout->scratch = scratch;
    readout->inks = inks;
  }
  return FALSE;
}


static gboolean _execute_step(dt_dev_pixelpipe_iop_t *piece, dt_pipe_pixels_t *image,
                              dt_preview_readout_t *readout)
{
  dt_dev_pixelpipe_t *const pipe = piece->pipe;
  const dt_iop_module_t *const module = piece->module;
  const dt_iop_roi_t *const roi_in = &piece->processed_roi_in;
  const dt_iop_roi_t *const roi_out = &piece->processed_roi_out;

  // a mask view only needs geometry and delivery after its producer
  if(dt_pipe_is_full(pipe) && dt_pipe_mask_display(pipe)
     && !(module->operation_tags() & IOP_TAG_DISTORT) && !dt_iop_module_is_gamma(module)
     && dt_iop_buffer_dsc_to_bpp(&image->format) == piece->plan.bpp
     && !memcmp(roi_in, roi_out, sizeof(*roi_in)))
    return FALSE;

  const size_t size = _planned_bytes(piece);
  dt_hash_t hash = _image_key(piece);
  if(piece->reuse.rebuild && dt_dev_pixelpipe_cache_available(pipe, hash, size))
    hash = DT_INVALID_HASH;
  void *storage;
  dt_iop_buffer_dsc_t *const pending = dt_dev_pixelpipe_cache_reserve(pipe, piece, hash, size, &storage);
  if(!pending) return TRUE;

  if(piece->raster_bytes) _discard_rasters(piece);
  g_clear_pointer(&piece->readout, dt_dev_readout_free);
  dt_pipe_pixels_t input = *image;
  *image = (dt_pipe_pixels_t){ .host = storage, .format = piece->plan.format };
  const gboolean success = _dispatch(piece, &input, image, readout->observations);
  dt_opencl_release_mem_object(input.device);
  if(!success) return TRUE;

  *pending = image->format;
  if(dt_pipe_mask_display(pipe))
    dt_dev_pixelpipe_invalidate_cacheline(pipe, image->host, "pipe mask display");

  if(g_hash_table_size(piece->raster_masks))
  {
    piece->raster_hash = pipe->nocache ? DT_INVALID_HASH : dt_dev_pixelpipe_piece_hash(piece, roi_out, TRUE);
    piece->raster_bytes = sizeof(float) * roi_out->width * roi_out->height
                          * g_hash_table_size(piece->raster_masks);
    pipe->mask_cache_size += piece->raster_bytes;
  }

  // a missing plane gives zero coverage for this render. A later retry
  // can supply it without changing the image key, so keep the suffix private
  if(_missing_raster(piece)) pipe->nocache = TRUE;

  if(darktable.unmuted & DT_DEBUG_NAN) _report_range(piece, image);
  return dt_iop_module_is_gamma(module) && _proof_output(piece, input.host, image->host, readout);
}

void dt_dev_pixelpipe_disable_after(dt_dev_pixelpipe_t *pipe, const char *op)
{
  for(GList *n = g_list_last(pipe->nodes); n; n = n->prev)
  {
    dt_dev_pixelpipe_iop_t *const piece = n->data;
    if(dt_iop_module_is(piece->module, op)) break;
    piece->filtered = TRUE;
  }
}

void dt_dev_pixelpipe_disable_before(dt_dev_pixelpipe_t *pipe, const char *op)
{
  for(GList *n = pipe->nodes; n; n = n->next)
  {
    dt_dev_pixelpipe_iop_t *const piece = n->data;
    if(dt_iop_module_is(piece->module, op)) break;
    piece->filtered = TRUE;
  }
}

static gboolean _execute(dt_dev_pixelpipe_t *pipe, const dt_develop_t *dev,
                         const dt_iop_roi_t *roi, dt_preview_readout_t *readout, void **output)
{
  dt_pipe_pixels_t pixels = { 0 };
  const GList *first = NULL;
  const dt_iop_roi_t *source = roi;
  for(const GList *n = g_list_last(pipe->nodes); n; n = n->prev)
  {
    const dt_dev_pixelpipe_iop_t *const p = n->data;
    if(!p->plan.active) continue;
    if(!p->reuse.rebuild
       && dt_dev_pixelpipe_cache_read(pipe, p, _image_key(p), _planned_bytes(p), &pixels.host))
    {
      dt_print_pipe(DT_DEBUG_PIPE, "pipe data: cache HIT", pipe, p->module, DT_DEVICE_NONE,
                    &p->processed_roi_in, &p->processed_roi_out);
      break;
    }
    // a consumer preceding the detail producer must see the same inputs
    // on a warm run as it would see on the first one
    if(p == pipe->detail_source && pipe->scharr.data) dt_dev_clear_scharr_mask(pipe);
    first = n;
    source = &p->processed_roi_in;
  }

  if(_dev_pixelpipe_early_exit(dev, pipe)) return TRUE;
  if(!pixels.host && _read_source(pipe, source, &pixels.host)) return TRUE;
  pixels.format = pipe->dsc;
  for(const GList *n = first; n; n = n->next)
  {
    dt_dev_pixelpipe_iop_t *const piece = n->data;
    if(!piece->plan.active) continue;
    if(_pipe_has_shutdown(pipe) || _execute_step(piece, &pixels, readout))
    {
      dt_opencl_release_mem_object(pixels.device);
      return TRUE;
    }
  }

#ifdef HAVE_OPENCL
  if(pixels.device)
  {
    const gboolean copied = _readback(pipe, &pixels, roi);
    dt_opencl_release_mem_object(pixels.device);
    if(!copied) return TRUE;
  }
#endif
  pipe->dsc = pixels.format;
  *output = pixels.host;
  return FALSE;
}

// what the pipe's output values mean, from the nodes this run processes.
// without colorout the values stay in the working RGB, as for
// dt_dev_image() with no output
static void _resolve_output_encoding(dt_dev_pixelpipe_t *pipe,
                                     dt_develop_t *dev)
{
  gboolean colorout = FALSE;
  for(GList *n = pipe->nodes; n && !colorout; n = g_list_next(n))
  {
    const dt_dev_pixelpipe_iop_t *piece = n->data;
    colorout = dt_dev_pixelpipe_piece_active(piece) && dt_iop_module_is(piece->module, "colorout");
  }
  const dt_iop_order_iccprofile_info_t *const work = dt_ioppr_get_pipe_work_profile_info(pipe);
  dt_color_encoding_t *const encoding = &pipe->output_encoding;
  if(colorout)
    *encoding = pipe->colorout_encoding;
  else if(work)
  {
    // for the modules after colorout
    dt_ioppr_set_pipe_output_profile_info(dev, pipe, work->type, work->filename,
                                          work->profile, work->intent);
    // no target: nothing above reference white, nothing to clip
    pipe->output_headroom = 1.0f;
    pipe->output_clip = FALSE;
    memset(encoding, 0, sizeof(*encoding));
    encoding->type = work->type;
    g_strlcpy(encoding->filename, work->filename, sizeof(encoding->filename));
    encoding->profile = work->profile;
    encoding->intent = work->intent;
    encoding->headroom = pipe->output_headroom;
  }
  else
  {
    memset(encoding, 0, sizeof(*encoding));
    encoding->type = DT_COLORSPACE_NONE;
  }
  pipe->view_encoding = *encoding;
  if(!colorout) pipe->resolved_proof = (dt_color_proof_t){ 0 };
  if(pipe->resolved_proof.device.profile && dt_pipe_is_screen(pipe))
    pipe->view_encoding = (dt_color_encoding_t){
      .type = DT_COLORSPACE_LIN_REC2020, .intent = DT_INTENT_RELATIVE_COLORIMETRIC,
      .profile = dt_colorspaces_get_profile(DT_COLORSPACE_LIN_REC2020, "", DT_PROFILE_DIRECTION_OUT)->profile,
      .headroom = pipe->resolved_proof.headroom };
}

// the cache line can be reused by the next run, so the frame owns a copy
static dt_frame_t *_make_frame(dt_dev_pixelpipe_t *pipe,
                               const float *buf,
                               const dt_iop_roi_t *roi,
                               const dt_dev_zoom_pos_t pts)
{
  dt_frame_geometry_t geometry = { .width = roi->width, .height = roi->height, .scale = roi->scale };
  for(int i = 0; i < 6; i++) geometry.zoom_pos[i] = pts[i] * pipe->iscale;
  const dt_frame_proof_t proof = {
    .mode = pipe->proof.mode,
    .problem = pipe->resolved_proof.problem,
    .paper = pipe->resolved_proof.paper,
    .device_headroom = pipe->resolved_proof.headroom,
    .delivery = pipe->delivery.profile,
    .headroom = pipe->delivery.target.headroom,
    .sdr_base = pipe->resolved_proof.sdr_base,
    .driver_managed = pipe->proof.driver_managed && !pipe->delivery.separation.profile,
    .simulation = pipe->resolved_proof.simulation
  };
  const dt_color_encoding_t *const encoding =
    pipe->mask_display ? &pipe->output_encoding : &pipe->view_encoding;
  dt_frame_t *const frame = dt_frame_new(buf, &geometry, encoding, pipe->output.serial, &proof);
  // the renditions the GUI draws, made here rather than in its draw: the
  // output's, and GTK's for navigation, the filmstrip and focus peaking
  if(frame)
  {
    if(pipe->output.format == DT_FRAME_RGB24)
      dt_frame_surface(frame, &pipe->output.image);
    else
      dt_frame_float(frame, &pipe->output.image);
  }
  if(frame && !dt_pipe_is_image(pipe)
     && (dt_pipe_is_preview(pipe)
         || (darktable.gui && g_atomic_int_get(&darktable.gui->show_focus_peaking))))
    dt_frame_surface(frame, &pipe->output.device);
  return frame;
}

static gboolean _publish_output(dt_dev_pixelpipe_t *pipe,
                                dt_develop_t *dev,
                                const dt_iop_roi_t *roi,
                                const dt_dev_zoom_pos_t pts,
                                const dt_hash_t hash,
                                void *buf,
                                const dt_iop_buffer_dsc_t *dsc,
                                dt_preview_readout_t *readout)
{
  const gboolean screen = dt_pipe_is_screen(pipe);
  dt_frame_t *frame = NULL;
  if(screen)
  {
    if(dt_pipe_status(pipe) != DT_DEV_PIXELPIPE_RUNNING || dev->gui_leaving) return FALSE;
    frame = _make_frame(pipe, buf, roi, pts);
    if(!frame) return FALSE;
    if(dev->gui_attached && dt_pipe_status(pipe) == DT_DEV_PIXELPIPE_RUNNING)
    {
      for(const GList *n = pipe->nodes; n; n = n->next)
      {
        dt_dev_pixelpipe_iop_t *const p = n->data;
        if((p->readout && _requires_readout(p)) || p->plan.info)
        {
          if(!readout->observations)
            readout->observations = dt_calloc1_align_type(dt_dev_observations_t);
          dt_dev_readout_t *const result = g_new(dt_dev_readout_t, 1);
          *result = p->readout ? *p->readout
            : (dt_dev_readout_t){ .module = p->module, .value = p->plan.info };
          result->frame_width = roi->width;
          result->frame_height = roi->height;
          result->value = g_bytes_ref(result->value);
          readout->observations->results = g_slist_prepend(readout->observations->results, result);
        }
        if(p->plan.preview_histogram && p->histogram_hash != DT_INVALID_HASH)
          _save_histogram(readout->observations, p);
      }
      if(readout->pixels) _measure_preview(dev, pipe, dsc, readout);
    }
  }

  dt_pthread_mutex_lock(&pipe->backbuf_mutex);
  const gboolean accepted = dt_pipe_processing(pipe)
    && (!screen || (!(pipe->changed & ~DT_DEV_PIPE_ZOOMED) && dt_pipe_accept(pipe)));
  if(accepted)
  {
    pipe->backbuf_hash = hash;
    pipe->backbuf_width = roi->width;
    pipe->backbuf_height = roi->height;
    if(screen)
    {
      dt_frame_t *old = pipe->frame;
      pipe->frame = frame;
      frame = old;
      pipe->output_imgid = pipe->image.id;
      dt_dev_observations_t *const pending = pipe->observations;
      pipe->observations = readout->observations;
      readout->observations = pending;
    }
    else
      pipe->backbuf = buf;
  }
  dt_pthread_mutex_unlock(&pipe->backbuf_mutex);
  dt_frame_unref(frame);

  return accepted;
}

static void _device_failure(void)
{
  darktable.opencl->error_count++; // increase error count
  if(darktable.opencl->error_count == DT_OPENCL_MAX_ERRORS)
  {
    // too frequent opencl errors encountered: this is a clear sign
    // of a broken setup. give up on opencl during this session.
    darktable.opencl->stopped = TRUE;
    dt_print(DT_DEBUG_OPENCL,
             "[opencl] frequent opencl errors encountered; disabling"
             " opencl for this session!\n");
    dt_control_log
      (_("OpenCL errors encountered; disabling OpenCL for this session!"
         " some possible causes:\n"
         "  - OpenCL out of resources due to preference settings. please try with defaults,\n"
         "  - buggy driver for some device. please run darktable with `-d opencl' to identify,\n"
         "  - some drivers don't support needed number of events,\n"
         "  - too small headroom settings while using 'use all device memory'."));
    // also remove "opencl" from capabilities so that the preference entry is greyed out
    dt_capabilities_remove("opencl");
  }
}

static gboolean _attempt(dt_dev_pixelpipe_t *pipe, dt_develop_t *dev,
                         const dt_iop_roi_t *roi, const dt_dev_zoom_pos_t pts,
                         const dt_hash_t key, dt_dev_measurements_t *measurements)
{
  pipe->plan_device = pipe->devid;
  pipe->mask_display = DT_DEV_PIXELPIPE_DISPLAY_NONE;
  pipe->mask_display_empty = FALSE;
  pipe->bypass_blendif = FALSE;
  pipe->opencl_error = FALSE;

  void *buf = NULL;
  dt_preview_readout_t readout = { .observations = _begin_observations(measurements) };
  _prepare_reuse(pipe, readout.observations);
  const gboolean failed = _execute(pipe, dev, roi, &readout, &buf);
  if(pipe->devid > DT_DEVICE_CPU && dt_opencl_events_flush(pipe->devid, TRUE) != CL_SUCCESS)
    pipe->opencl_error = TRUE;

  const gboolean complete = !failed && !pipe->opencl_error && dt_pipe_processing(pipe)
    && _publish_output(pipe, dev, roi, pts, _region_hash(pipe, key, roi), buf, &pipe->dsc, &readout);
  _finish_auxiliary(pipe, complete);
  dt_dev_pixelpipe_cache_finish(pipe, complete);
  _discard_observations(readout.observations);
  dt_free_align(readout.inks);
  dt_free_align(readout.scratch);
  return complete;
}

gboolean dt_dev_pixelpipe_render(dt_dev_pixelpipe_t *pipe, dt_develop_t *dev,
                                 const dt_dev_render_request_t *request, const int devid)
{
  if(dt_atomic_get_int(&pipe->shutdown) != DT_DEV_PIXELPIPE_STOP_NODES)
    dt_atomic_set_int(&pipe->shutdown, DT_DEV_PIXELPIPE_PROCESSING);
  pipe->runs++;
  pipe->opencl_enabled = dt_opencl_running();
  const gboolean claimed = devid > DT_DEVICE_CPU;
  pipe->devid = pipe->opencl_enabled
    ? (claimed ? devid : dt_opencl_lock_device(pipe->type)) : DT_DEVICE_CPU;
  if(!claimed) dt_dev_pixelpipe_cache_checkmem(pipe, FALSE);
  if(pipe->devid > DT_DEVICE_CPU) dt_opencl_events_reset(pipe->devid);

  const dt_iop_roi_t *const roi = &request->roi;
  pipe->final_width = roi->width;
  pipe->final_height = roi->height;
  const float zx = (roi->x + 0.5f * roi->width) / roi->scale;
  const float zy = (roi->y + 0.5f * roi->height) / roi->scale;
  dt_dev_zoom_pos_t pts = { zx, zy, zx + 1000.f, zy, zx, zy + 1000.f };

  dt_pthread_mutex_lock(&pipe->busy_mutex);
  dt_dev_pixelpipe_transform(pipe, TRUE, 0, DT_DEV_TRANSFORM_DIR_ALL_GEOMETRY, pts, 3);
  _resolve_output_encoding(pipe, dev);
  if(pipe->view.fast)
    pipe->type |= DT_DEV_PIXELPIPE_FAST;
  else
    pipe->type &= ~DT_DEV_PIXELPIPE_FAST;

  dt_dev_measurements_t *const measurements = dev->gui_attached && pipe == dev->preview_pipe
    ? _get_measurements(pipe) : NULL;
  dt_dev_pixelpipe_cache_begin(pipe);
  const dt_dev_pixelpipe_iop_t *const last =
    _plan_request(pipe, dev, request, measurements ? measurements->module : NULL);
  const dt_hash_t key = last ? last->plan.output : pipe->source_key;
  dt_print_pipe(DT_DEBUG_PIPE, "pipe starting", pipe, NULL, pipe->devid, NULL, roi, "'%s' ID=%i",
                pipe->image.filename, pipe->image.id);
  dt_print_mem_usage("before pixelpipe process");

  gboolean complete = _attempt(pipe, dev, roi, pts, key, measurements);
  if(pipe->devid > DT_DEVICE_CPU && !claimed) dt_opencl_unlock_device(pipe->devid);
  if(pipe->opencl_error)
  {
    dt_print_pipe(DT_DEBUG_PIPE | DT_DEBUG_OPENCL, "pipe restarting on CPU",
                  pipe, NULL, pipe->devid, NULL, roi, "ID=%i", pipe->image.id);
    _device_failure();
    pipe->opencl_enabled = FALSE;
    pipe->devid = DT_DEVICE_CPU;
    dt_dev_pixelpipe_cache_flush(pipe);
    dt_dev_pixelpipe_cache_begin(pipe);
    complete = _attempt(pipe, dev, roi, pts, key, measurements);
  }
  pipe->devid = DT_DEVICE_CPU;
  _release_measurements(measurements);
  dt_pthread_mutex_unlock(&pipe->busy_mutex);

  if(!complete) return TRUE;
  if(!claimed) dt_dev_pixelpipe_cache_report(pipe);
  dt_print_pipe(DT_DEBUG_PIPE, "pipe finished", pipe, NULL, pipe->plan_device, roi, NULL,
                "'%s' ID=%i", pipe->image.filename, pipe->image.id);
  dt_print_mem_usage("after pixelpipe process");
  return FALSE;
}

gboolean dt_dev_pixelpipe_process(dt_dev_pixelpipe_t *pipe, dt_develop_t *dev,
                                  const int x, const int y, const int width, const int height,
                                  const float scale, const int devid)
{
  const dt_dev_render_request_t request = { .roi = { x, y, width, height, scale } };
  return dt_dev_pixelpipe_render(pipe, dev, &request, devid);
}

gboolean dt_dev_pixelpipe_process_no_gamma(dt_dev_pixelpipe_t *pipe, dt_develop_t *dev,
                                           const int x, const int y, const int width, const int height,
                                           const float scale)
{
  const dt_dev_render_request_t request = { .roi = { x, y, width, height, scale }, .omit_gamma = TRUE };
  return dt_dev_pixelpipe_render(pipe, dev, &request, DT_DEVICE_NONE);
}

void dt_dev_pixelpipe_clip_output(float *const out,
                                  const float *const in,
                                  const size_t npixels)
{
  DT_OMP_FOR()
  for(size_t k = 0; k < 4 * npixels; k++)
    out[k] = (k & 3) == 3 ? in[k] : CLIP(in[k]);
}

dt_frame_t *dt_dev_pixelpipe_frame(dt_dev_pixelpipe_t *pipe)
{
  dt_pthread_mutex_lock(&pipe->backbuf_mutex);
  dt_frame_t *frame = dt_frame_ref(pipe->frame);
  dt_pthread_mutex_unlock(&pipe->backbuf_mutex);
  return frame;
}

void dt_dev_pixelpipe_get_dimensions(dt_dev_pixelpipe_t *pipe,
                                     dt_develop_t *dev,
                                     const int width_in,
                                     const int height_in,
                                     int *width,
                                     int *height)
{
  dt_pthread_mutex_lock(&pipe->busy_mutex);
  dt_iop_roi_t roi_in = (dt_iop_roi_t){ 0, 0, width_in, height_in, 1.0f };
  dt_print_pipe(DT_DEBUG_PIPE,
                "get dimensions",
                pipe, NULL, DT_DEVICE_NONE, &roi_in, NULL, "ID=%i", pipe->image.id);
  dt_iop_roi_t roi_out = roi_in;
  for(GList *n = pipe->nodes; n; n = n->next)
  {
    dt_dev_pixelpipe_iop_t *const piece = n->data;
    dt_iop_module_t *const module = piece->module;

    piece->buf_in = roi_in;

    // skip this module?
    if(dt_dev_pixelpipe_piece_active(piece))
    {
      module->modify_roi_out(module, piece, &roi_out, &roi_in);
      if((darktable.unmuted & DT_DEBUG_PIPE)
          && dt_iop_module_modifies_roi_out(module))
      {
        const gboolean modified = memcmp(&roi_out, &roi_in, sizeof(dt_iop_roi_t));
        dt_print_pipe(DT_DEBUG_PIPE,
                      modified ? "modified roi OUT" : "identical roi OUT",
                      pipe, module, DT_DEVICE_NONE, &roi_in, &roi_out);
      }
    }
    else
    {
      // pass through regions of interest for gui post expose events
      roi_out = roi_in;
    }

    piece->buf_out = roi_out;
    roi_in = roi_out;
  }
  *width = roi_out.width;
  *height = roi_out.height;
  dt_pthread_mutex_unlock(&pipe->busy_mutex);
}

// ensure ping-pong buffer [idx] can hold at least 'num_floats' floats.
// returns pointer or NULL on OOM.
static float *_ensure_distort_buf(dt_dev_pixelpipe_t *pipe, const int idx, const size_t num_floats)
{
  const size_t needed = num_floats * sizeof(float);
  if(pipe->mask_distort_buf_size[idx] >= needed)
    return pipe->mask_distort_buf[idx];

  dt_free_align(pipe->mask_distort_buf[idx]);
  pipe->mask_distort_buf[idx] = dt_alloc_align_float(num_floats);
  pipe->mask_distort_buf_size[idx] = pipe->mask_distort_buf[idx] ? needed : 0;
  return pipe->mask_distort_buf[idx];
}

static void _free_distort_bufs(dt_dev_pixelpipe_t *pipe)
{
  for(int i = 0; i < 2; i++)
  {
    dt_free_align(pipe->mask_distort_buf[i]);
    pipe->mask_distort_buf[i] = NULL;
    pipe->mask_distort_buf_size[i] = 0;
  }
}

static dt_hash_t _mask_key(const dt_hash_t source, const dt_dev_pixelpipe_iop_t *target)
{
  return dt_hash(source, &target->plan.geometry, sizeof(target->plan.geometry));
}

dt_hash_t dt_dev_pixelpipe_raster_hash(const dt_dev_pixelpipe_iop_t *source,
                                       const dt_dev_pixelpipe_iop_t *target, const dt_mask_id_t id)
{
  const dt_hash_t key = dt_hash(source->raster_hash, &id, sizeof(id));
  return _mask_key(key, target);
}

/* The per-piece distorted mask caches are a pure performance optimization, without
   them we simply distort from the source module for every request.
   As one cacheline takes a full float mask at the pieces roi_out we don't want them
   to compete with the pixelpipe cache and tiling on low-mem systems, we use the same
   threshold as the pixelpipe cache trimming code here.
*/
static inline gboolean _use_mask_cache(void)
{
  return dt_get_available_mem() >= DT_MEGA * 6000;
}

// release a cached mask and account for the freed memory
void dt_dev_pixelpipe_clear_mask_cache(dt_dev_pixelpipe_t *pipe,
                                       dt_dev_distorted_mask_cache_t *c)
{
  dt_free_align(c->data);
  if(pipe)
    pipe->mask_cache_size -= MIN(pipe->mask_cache_size, c->size);
  memset(c, 0, sizeof(dt_dev_distorted_mask_cache_t));
}

/* make sure the cacheline can hold num_floats, reallocating as required.
   returns FALSE if we can't or don't want to cache, in that case any
   possibly available data have been released.
*/
gboolean dt_dev_pixelpipe_prepare_mask_cache(dt_dev_pixelpipe_iop_t *piece,
                                            dt_dev_distorted_mask_cache_t *c,
                                            const size_t num_floats)
{
  dt_dev_pixelpipe_t *pipe = piece->pipe;
  const size_t needed = num_floats * sizeof(float);

  // also releases data kept from before the user lowered the resource level
  if(pipe->nocache || !_use_mask_cache() || num_floats == 0)
  {
    dt_dev_pixelpipe_clear_mask_cache(pipe, c);
    return FALSE;
  }

  // realloc only if size changed
  if(c->data && c->size != needed)
    dt_dev_pixelpipe_clear_mask_cache(pipe, c);

  if(!c->data)
  {
    c->data = dt_alloc_align_float(num_floats);
    if(!c->data) return FALSE;
    c->size = needed;
    pipe->mask_cache_size += needed;
  }
  return TRUE;
}

static void _clear_piece_mask_caches(dt_dev_pixelpipe_iop_t *piece)
{
  dt_dev_pixelpipe_clear_mask_cache(piece->pipe, &piece->raster_mask_cache);
  dt_dev_pixelpipe_clear_mask_cache(piece->pipe, &piece->drawn_mask_cache);
}

static inline gboolean _distort_piece_roi(const dt_dev_pixelpipe_iop_t *piece)
{
  const gboolean missing =
    (piece->plan.distort_mask == NULL)
      && memcmp(&piece->processed_roi_in, &piece->processed_roi_out, sizeof(dt_iop_roi_t));

  if(missing)
    dt_print_pipe(DT_DEBUG_ALWAYS,
      "distort mask request",
      piece->pipe, piece->module, DT_DEVICE_NONE,
      &piece->processed_roi_in, &piece->processed_roi_out,
      "misses distort_mask() function");
  return missing;
}

static inline gboolean _empty_finalscale(const dt_dev_pixelpipe_iop_t *piece)
{
  return dt_iop_module_is_finalscale(piece->module)
      && piece->processed_roi_in.width == 0
      && piece->processed_roi_in.height == 0;

}

dt_dev_pixelpipe_iop_t *dt_dev_pixelpipe_raster_source(const dt_dev_pixelpipe_iop_t *sink,
                                                       const char *operation,
                                                       const int instance)
{
  for(dt_dev_pixelpipe_iop_t *p = sink->plan.previous; p; p = p->plan.previous)
    if(p->multi_priority == instance && dt_iop_module_is(p->module, operation))
      return p;
  return NULL;
}

gboolean dt_dev_pixelpipe_writes_raster(const dt_dev_pixelpipe_iop_t *piece)
{
  const dt_develop_blend_params_t *const bp = piece->blendop_data;
  return piece->plan.active && ((bp && bp->mask_mode > DEVELOP_MASK_ENABLED)
                                || (piece->module->flags() & IOP_FLAGS_WRITE_RASTER));
}

// only a boundary with a matching source and coordinate mapping can
// terminate the walk before it reaches the source
static const float *_mask_at(const dt_dev_pixelpipe_iop_t *source, const dt_hash_t key,
                             const float *mask, dt_dev_pixelpipe_iop_t *target)
{
  if(target == source) return mask;
  const gboolean distort = target->plan.distort_mask && !_empty_finalscale(target);
  dt_dev_distorted_mask_cache_t *const cache = &target->raster_mask_cache;
  const dt_hash_t hash = distort ? _mask_key(key, target) : DT_INVALID_HASH;
  if(distort && cache->data && cache->hash == hash && !target->pipe->nocache && _use_mask_cache())
    return cache->data;

  const float *const in = _mask_at(source, key, mask, target->plan.previous);
  if(!in || _distort_piece_roi(target)) return NULL;
  if(!distort) return in;

  const dt_iop_roi_t *const roi = &target->processed_roi_out;
  const size_t count = (size_t)roi->width * roi->height;
  dt_dev_pixelpipe_t *const pipe = target->pipe;
  const gboolean keep = dt_dev_pixelpipe_prepare_mask_cache(target, cache, count);
  float *const out = keep ? cache->data : _ensure_distort_buf(pipe, in == pipe->mask_distort_buf[0], count);
  if(!out) return NULL;
  target->plan.distort_mask(target->module, target, in, out, &target->processed_roi_in, roi);
  if(keep)
  {
    cache->hash = hash;
    cache->roi = *roi;
  }
  return out;
}

const float *dt_dev_get_raster_mask(const dt_dev_pixelpipe_iop_t *source, const dt_mask_id_t id,
                                     dt_dev_pixelpipe_iop_t *target)
{
  if(!source || !dt_dev_pixelpipe_writes_raster(source)) return NULL;
  const float *const mask = g_hash_table_lookup(source->raster_masks, GINT_TO_POINTER(id));
  if(!mask) return NULL;
  const dt_hash_t key = dt_hash(source->raster_hash, &id, sizeof(id));
  const float *const result = _mask_at(source, key, mask, target);
  if(!result) target->process_failed = TRUE;
  return result;
}

float *dt_dev_export_raster_mask(dt_dev_pixelpipe_iop_t *source, const dt_mask_id_t id,
                                 gboolean *free_mask)
{
  *free_mask = FALSE;
  dt_dev_pixelpipe_iop_t *last = g_list_last(source->pipe->nodes)->data;
  if(!last->plan.active) last = last->plan.previous;
  const float *const mask = dt_dev_get_raster_mask(source, id, last);
  float *const original = g_hash_table_lookup(source->raster_masks, GINT_TO_POINTER(id));
  if(mask == original) return original;
  if(!mask) return NULL;

  // OpenEXR retains all channel pointers until the file is written
  const dt_iop_roi_t *const roi = &last->processed_roi_out;
  float *const copy = dt_iop_image_alloc(roi->width, roi->height, 1);
  if(copy)
  {
    dt_iop_image_copy(copy, mask, (size_t)roi->width * roi->height);
    *free_mask = TRUE;
  }
  return copy;
}

void dt_dev_clear_scharr_mask(dt_dev_pixelpipe_t *pipe)
{
  if(pipe->scharr.data) dt_free_align(pipe->scharr.data);
  memset(&pipe->scharr, 0, sizeof(dt_dev_detail_mask_t));

  // invalidate all per-piece mask caches since the source data is gone
  for(GList *iter = pipe->nodes; iter; iter = g_list_next(iter))
  {
    dt_dev_pixelpipe_iop_t *piece = iter->data;
    _clear_piece_mask_caches(piece);
  }
}

gboolean dt_dev_write_scharr_mask(dt_dev_pixelpipe_iop_t *piece,
                                  float *const restrict src,
                                  const dt_iop_roi_t *const roi,
                                  const gboolean rawmode)
{
  dt_dev_pixelpipe_t *p = piece->pipe;
  dt_dev_clear_scharr_mask(p);
  if(p->tiling) goto error;

  float *mask = dt_masks_calc_scharr_mask(&piece->plan.format, src, roi->width, roi->height, rawmode);
  if(!mask) goto error;

  p->scharr.data = mask;
  p->scharr.size = sizeof(float) * roi->width * roi->height;
  memcpy(&p->scharr.roi, roi, sizeof(dt_iop_roi_t));

  p->scharr.hash = dt_dev_pixelpipe_piece_hash(piece, roi, TRUE);

  dt_print_pipe(DT_DEBUG_PIPE | DT_DEBUG_VERBOSE, "write scharr mask CPU",
                p, NULL, DT_DEVICE_CPU, roi, NULL);
  return FALSE;

 error:
  piece->process_failed = TRUE;
  dt_print_pipe(DT_DEBUG_ALWAYS,
                "couldn't write scharr mask CPU",
                p, NULL, DT_DEVICE_CPU, roi, NULL);
  return TRUE;
}

#ifdef HAVE_OPENCL
int dt_dev_write_scharr_mask_cl(dt_dev_pixelpipe_iop_t *piece,
                                const cl_mem in,
                                const dt_iop_roi_t *const roi,
                                const gboolean rawmode)
{
  dt_dev_pixelpipe_t *p = piece->pipe;
  dt_dev_clear_scharr_mask(p);

  if(p->tiling)
    return DT_OPENCL_PROCESS_CL;

  const int width = roi->width;
  const int height = roi->height;
  const int devid = p->devid;

  cl_mem out = NULL;
  cl_mem tmp = NULL;
  float *mask = NULL;

  cl_int err = DT_OPENCL_SYSMEM_ALLOCATION;
  mask = dt_alloc_align_float((size_t)width * height);
  out = dt_opencl_alloc_device_buffer(devid, sizeof(float) * width * height);
  tmp = dt_opencl_alloc_device_buffer(devid, sizeof(float) * width * height);
  if((mask == NULL) || (tmp == NULL) || (out == NULL)) goto error;

  const gboolean wboff = !piece->plan.format.temperature.enabled || !rawmode;

  const dt_aligned_pixel_t wb =
      { wboff ? 1.0f : 1.0f / piece->plan.format.temperature.coeffs[0],
        wboff ? 1.0f : 1.0f / piece->plan.format.temperature.coeffs[1],
        wboff ? 1.0f : 1.0f / piece->plan.format.temperature.coeffs[2], 1.0f };

  err = dt_opencl_enqueue_kernel_2d_args(devid, darktable.opencl->blendop->kernel_calc_Y0_mask, width, height,
     CLARG(tmp), CLARG(in), CLARG(width), CLARG(height), CLARG(wb));
  if(err != CL_SUCCESS) goto error;

  err = dt_opencl_enqueue_kernel_2d_args(devid,
     darktable.opencl->blendop->kernel_calc_scharr_mask, width, height,
     CLARG(tmp), CLARG(out), CLARG(width), CLARG(height));
  if(err != CL_SUCCESS) goto error;

  err = dt_opencl_read_buffer_from_device(devid, mask, out,
                                          0, sizeof(float) * width * height, TRUE);
  if(err != CL_SUCCESS) goto error;

  p->scharr.data = mask;
  p->scharr.size = sizeof(float) * width * height;
  memcpy(&p->scharr.roi, roi, sizeof(dt_iop_roi_t));

  p->scharr.hash = dt_dev_pixelpipe_piece_hash(piece, roi, TRUE);

  dt_print_pipe(DT_DEBUG_PIPE | DT_DEBUG_VERBOSE, "write scharr mask CL",
                p, NULL, devid, roi, NULL);

  error:
  if(err != CL_SUCCESS)
  {
    dt_print_pipe(DT_DEBUG_ALWAYS,
                  "couldn't write scharr mask CL", p, NULL, devid, roi, NULL,
                  "%s", cl_errstr(err));
    dt_free_align(mask);
  }
  dt_opencl_release_mem_object(out);
  dt_opencl_release_mem_object(tmp);
  return err;
}
#endif

const float *dt_dev_distort_detail_mask(dt_dev_pixelpipe_iop_t *piece,
                                        const float *src, const dt_hash_t key)
{
  const dt_dev_pixelpipe_iop_t *const producer = piece->pipe->detail_source;
  if(!producer || piece->iop_order < producer->iop_order) return NULL;
  // demosaic produces detail before resampling, rawprepare after cropping
  const dt_dev_pixelpipe_iop_t *const source =
    producer->detail_roi == &producer->processed_roi_in ? producer->plan.previous : producer;
  return _mask_at(source, key, src, piece);
}

dt_hash_t dt_dev_pixelpipe_piece_hash(const dt_dev_pixelpipe_iop_t *piece,
                                      const dt_iop_roi_t *roi,
                                      const gboolean include)
{
  return _region_hash(piece->pipe, include ? piece->plan.output : piece->plan.input, roi);
}


// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
