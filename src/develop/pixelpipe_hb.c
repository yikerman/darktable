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
#include "common/iop_order.h"
#include "common/imagebuf.h"
#include "common/interpolation.h"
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
#include "halide/trc.h"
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

// benchmarking and pfm dumps should happen for these pipes if there is no shutdown request
static inline gboolean _is_debug_pipe(dt_dev_pixelpipe_t *pipe)
{
  return (dt_pipe_is_full(pipe) || dt_pipe_is_export(pipe))
      && (dt_atomic_get_int(&pipe->shutdown) == DT_DEV_PIXELPIPE_PROCESSING);
}

static void _discard_drawn(dt_dev_pixelpipe_iop_t *piece)
{
  g_clear_pointer(&piece->drawn, g_hash_table_unref);
}

static void _discard_all_drawn(dt_dev_pixelpipe_t *pipe)
{
  for(GList *n = pipe->nodes; n; n = n->next) _discard_drawn(n->data);
  g_clear_pointer(&pipe->coverage, g_hash_table_unref);
}

static void _discard_rasters(dt_dev_pixelpipe_iop_t *piece)
{
  piece->pipe->mask_cache_size -= piece->raster_bytes;
  piece->raster_bytes = 0;
  piece->raster_hash = DT_INVALID_HASH;
  g_hash_table_remove_all(piece->raster_masks);
}

#include "develop/pixelpipe_cache.c"

void dt_dev_pixelpipe_retain_drawn(dt_dev_coverage_t *d, dt_halide_buffer_t *plane)
{
  if(d->plane || !plane || (d->pipe->nocache && !d->shared)) return;
  const size_t bytes = sizeof(float) * plane->shape[0].extent * plane->shape[1].extent;
  d->plane = dt_halide_ref(plane);
  d->pipe->mask_cache_size += bytes;
}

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
  default:                          return "DT_DEV_PIXELPIPE_STOP_UNDEFINED";
  }
}

void dt_print_pipe_ext(const char *title,
                       const dt_dev_pixelpipe_t *pipe,
                       const dt_iop_module_t *module,
                       const dt_iop_roi_t *roi_in,
                       const dt_iop_roi_t *roi_out,
                       const char *msg, ...)
{
  char vtit[128];
  char vmod[128];
  char order[64] = { 0 };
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

  dt_print_ext("%-25s %-16s %-22s %4s %s%s%s%s",
               vtit, pname, vmod, order, roi, roo, masking, vbuf);
}

static gboolean _dev_pixelpipe_init_cached(dt_dev_pixelpipe_t *pipe,
                                           const int32_t entries,
                                           const uint32_t delay);
gboolean dt_dev_pixelpipe_init_export(dt_dev_pixelpipe_t *pipe,
                                      const int32_t width,
                                      const int32_t height,
                                      const int levels,
                                      const gboolean store_masks)
{
  const gboolean res =
    _dev_pixelpipe_init_cached(pipe, DT_PIPECACHE_MIN, 1);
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
    _dev_pixelpipe_init_cached(pipe, DT_PIPECACHE_MIN, 1);
  pipe->type = DT_DEV_PIXELPIPE_THUMBNAIL;
  return res;
}

gboolean dt_dev_pixelpipe_init_dummy(dt_dev_pixelpipe_t *pipe,
                                     const int32_t width,
                                     const int32_t height)
{
  const gboolean res =
    _dev_pixelpipe_init_cached(pipe, 0, DT_DEV_AVERAGE_DELAY_START);
  pipe->type = DT_DEV_PIXELPIPE_THUMBNAIL;
  return res;
}

static gboolean _init_screen_pipe(dt_dev_pixelpipe_t *pipe, const dt_dev_pixelpipe_type_t type,
                                 const uint32_t delay)
{
  const int entries = darktable.pipe_cache ? DT_PIPECACHE_SCREEN : DT_PIPECACHE_MIN;
  const gboolean res = _dev_pixelpipe_init_cached(pipe, entries, delay);
  pipe->type = type;
  return res;
}

gboolean dt_dev_pixelpipe_init_preview(dt_dev_pixelpipe_t *pipe)
{
  return _init_screen_pipe(pipe, DT_DEV_PIXELPIPE_PREVIEW, DT_DEV_PREVIEW_AVERAGE_DELAY_START);
}

gboolean dt_dev_pixelpipe_init_preview2(dt_dev_pixelpipe_t *pipe)
{
  return _init_screen_pipe(pipe, DT_DEV_PIXELPIPE_PREVIEW2, DT_DEV_AVERAGE_DELAY_START);
}

gboolean dt_dev_pixelpipe_init(dt_dev_pixelpipe_t *pipe)
{
  return _init_screen_pipe(pipe, DT_DEV_PIXELPIPE_FULL, DT_DEV_AVERAGE_DELAY_START);
}

static gboolean _dev_pixelpipe_init_cached(dt_dev_pixelpipe_t *pipe,
                                           const int32_t entries,
                                           const uint32_t delay)
{
  pipe->halide = darktable.compute_backend;
  pipe->loading = FALSE;
  pipe->input_changed = FALSE;
  pipe->changed = DT_DEV_PIPE_UNCHANGED;
  dt_pipe_request(pipe);
  pipe->processed_width = pipe->backbuf_width = pipe->iwidth = pipe->final_width = 0;
  pipe->processed_height = pipe->backbuf_height = pipe->iheight = pipe->final_height = 0;
  pipe->nodes = NULL;
  pipe->backbuf = NULL;
  pipe->backbuf_dsc = (dt_iop_buffer_dsc_t){ 0 };
  pipe->frame = NULL;
  pipe->nested = NULL;
  pipe->decode_id = 0;
  pipe->measurements = NULL;
  pipe->observations = NULL;
  pipe->output_imgid = NO_IMGID;

  memset(&pipe->scharr, 0, sizeof(dt_dev_detail_mask_t));
  pipe->detail_sink = NULL;
  pipe->detail_source = NULL;

  dt_atomic_set_int(&pipe->shutdown, DT_DEV_PIXELPIPE_STOP_NO);
  pipe->device_error = FALSE;
  pipe->tiling = FALSE;
  pipe->requested_view = pipe->view = (dt_dev_pixelpipe_view_t){ 0 };
  pipe->settled = (dt_iop_roi_t){ 0 };
  pipe->mask_display = DT_DEV_PIXELPIPE_DISPLAY_NONE;
  pipe->mask_display_empty = FALSE;
  pipe->bypass_blendif = FALSE;
  pipe->average_delay = 1000 * delay;
  // a frame is float. exports and thumbnails set what they write
  pipe->levels = IMAGEIO_RGB | IMAGEIO_FLOAT;
  dt_pthread_mutex_init(&pipe->mutex);
  dt_pthread_mutex_init(&pipe->backbuf_mutex);
  dt_pthread_mutex_init(&pipe->busy_mutex);
  pipe->delivery = (dt_color_delivery_t){ 0 };
  pipe->resolved_proof = (dt_color_proof_t){ 0 };
  pipe->proof = DT_PROOF_NONE;
  pipe->gamut_warning = (dt_color_warning_t){ 0 };
  pipe->icc = DT_COLOR_TARGET_NONE;
  pipe->colorout_order = INT_MAX;
  pipe->forms = NULL;
  pipe->coverage = NULL;
  pipe->edit = NULL;
  pipe->store_all_raster_masks = FALSE;
  pipe->layers = NULL;
  pipe->work_profile_info = NULL;
  pipe->input_profile_info = NULL;
  pipe->profile_tables = NULL;
  pipe->output_profile_info = NULL;
  pipe->image_profile_info = NULL;
  pipe->image_headroom = 1.0f;
  memset(&pipe->output, 0, sizeof(pipe->output));
  pipe->output.image.type = DT_COLORSPACE_NONE;
  pipe->output.image.headroom = 1.0f;
  pipe->output.device.type = DT_COLORSPACE_NONE;
  pipe->output.device.headroom = 1.0f;
  pipe->window = DT_COLORSPACE_NONE;
  memset(&pipe->colorout_encoding, 0, sizeof(pipe->colorout_encoding));
  pipe->colorout_encoding.type = DT_COLORSPACE_NONE;
  pipe->output_clip = FALSE;
  memset(&pipe->output_encoding, 0, sizeof(pipe->output_encoding));
  pipe->output_encoding.type = DT_COLORSPACE_NONE;
  pipe->plan_complete = FALSE;
  pipe->runs = 0;
  pipe->mask_cache_size = 0;
  dt_dev_wb_set_neutral(&pipe->wb);
  return dt_dev_pixelpipe_cache_init(pipe, entries);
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
  const size_t allmem = darktable.dtresources.available;
  const size_t safemem = allmem > cachemem ? allmem - cachemem : 0;
  const size_t granted = MAX(safemem, DT_MEGA * 128);

  const gboolean warn = (cachemem > allmem / 2) || (granted < DT_MEGA * 1024);
  if(warn)
    dt_print_pipe(DT_DEBUG_PIPE | DT_DEBUG_TILING, "pipemem warning",
      pipe, NULL, NULL, NULL,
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
static dt_hash_t _source_key(const dt_dev_pixelpipe_t *pipe, const dt_iop_buffer_dsc_t *d)
{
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
  pipe->decode_id = 0;
  dt_pthread_mutex_lock(&dev->history_mutex);
  pipe->image = dev->image_storage;
  dt_pthread_mutex_unlock(&dev->history_mutex);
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
      pipe, NULL, NULL, NULL,
      "%s", dt_dev_pixelpipe_shutdown_to_str(stopper));
  else
    dt_print_pipe(DT_DEBUG_PIPE | DT_DEBUG_VERBOSE, "pipe shutdown request",
      pipe, NULL, NULL, NULL,
      "to %s %s. was %s",
      dt_dev_pixelpipe_shutdown_to_str(stopper),
      expected == DT_DEV_PIXELPIPE_STOP_NO ? "ignored" : "failed",
      dt_dev_pixelpipe_shutdown_to_str(expected));
}

static void _release_measurements(struct dt_dev_measurements_t *request);
static void _discard_observations(struct dt_dev_observations_t *obs);

static void _free_layer(gpointer data)
{
  dt_dev_layer_t *const layer = data;
  g_free(layer->name);
  dt_free_align(layer->pixels);
  g_free(layer);
}

void dt_dev_pixelpipe_cleanup(dt_dev_pixelpipe_t *pipe)
{
  dt_dev_pixelpipe_cleanup_nodes(pipe);
  dt_pthread_mutex_lock(&pipe->backbuf_mutex);
  // so now it's safe to clean up cache:
  dt_dev_pixelpipe_cache_cleanup(pipe);

  g_slist_free_full(pipe->layers, _free_layer);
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

  dt_halide_clear_tables(&pipe->profile_tables);
  _discard_all_drawn(pipe);
  // destroy all nodes
  for(GList *nodes = pipe->nodes; nodes; nodes = g_list_next(nodes))
  {
    dt_dev_pixelpipe_iop_t *piece = nodes->data;
    // printf("cleanup module `%s'\n", piece->module->name());
    dt_halide_clear_tables(&piece->tables);
    g_clear_pointer(&piece->arguments.values, g_ptr_array_unref);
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
    dt_masks_refine_bypass_cleanup(&piece->refine_bypass);
    free(piece);
  }
  g_list_free(pipe->nodes);
  pipe->nodes = NULL;

  dt_dev_clear_scharr_mask(pipe);
  pipe->detail_sink = NULL;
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
    if(dt_iop_module_is(module, "colorout")) pipe->colorout_order = piece->iop_order;
    piece->multi_priority = edit->multi_priority;
    piece->enabled = edit->enabled;
    piece->histogram_cst = IOP_CS_NONE;
    piece->colors = module->default_colorspace(module, pipe, NULL) == IOP_CS_RAW ? 1 : 4;
    piece->module = module;
    piece->pipe = pipe;
    _piece_input_grid(piece);
    piece->hash = DT_INVALID_HASH;
    piece->raster_masks = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL,
                                                (GDestroyNotify)dt_halide_free);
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
  const dt_iop_module_t *const previous_focus = pipe->view.focus;
  pipe->view = pipe->requested_view;
  pipe->edit = NULL;
  g_list_free_full(pipe->forms, (GDestroyNotify)dt_masks_free_form);
  pipe->forms = dt_masks_dup_forms_deep(dev->forms, NULL);

  const gboolean all = force || rebuild || pipe->image.p_width != dev->image_storage.p_width
                       || pipe->image.p_height != dev->image_storage.p_height;
  pipe->image.p_width = dev->image_storage.p_width;
  pipe->image.p_height = dev->image_storage.p_height;
  const gboolean output = pipe->changed & DT_DEV_PIPE_OUTPUT;
  if((all || output) && dt_pipe_is_screen(pipe) && !dt_pipe_is_image(pipe))
  {
    pipe->proof = dt_color_proof_snapshot(darktable.color_profiles);
    pipe->gamut_colorscheme = dev->gamut_warning.colorscheme;
    pipe->gamut_warning = (dt_color_warning_t)
      { .enabled = dev->gui_attached && pipe == dev->full.pipe && dev->gamut_warning.enabled,
        .lower = exp2f(dev->gamut_warning.lower),
        .upper = dev->gamut_warning.upper / 100.0f };
  }

  const GList *instance = dev->edits;
  for(GList *n = pipe->nodes; n; n = n->next, instance = instance->next)
  {
    dt_dev_pixelpipe_iop_t *const piece = n->data;
    dt_iop_module_t *const module = piece->module;
    const dt_dev_module_edit_t *const edit = instance->data;
    if(module == dev->last_edit) pipe->edit = piece;
    piece->filtered = pipe->view.filter && pipe->view.filter_order < edit->iop_order
                      && (pipe->view.filter & module->operation_tags());
    // a focused geometry operation can show its uncropped input
    const gboolean geometry = (previous_focus == module) != dt_pipe_has_focus(piece)
                              && (module->operation_tags() & IOP_TAG_DISTORT);
    if(!all && edit->revision == piece->edit_revision && !geometry
       && !(output && dt_iop_module_is(module, "colorout"))) continue;

    piece->enabled = _edit_enabled(pipe, dev, edit);
    // utility operations can enable themselves at commit
    dt_iop_commit_params(module, edit->params, edit->blend_params, pipe, piece);
    piece->edit_revision = edit->revision;
    dt_print_pipe(DT_DEBUG_PARAMS, "committed", pipe, module, NULL, NULL,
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

// each consumer holds a reference to the same samples, including any device copy
typedef struct dt_pipe_pixels_t
{
  dt_halide_buffer_t *pixels;
  dt_iop_buffer_dsc_t format;
} dt_pipe_pixels_t;

static gboolean _attempt_live(dt_dev_pixelpipe_t *pipe)
{
  return dt_pipe_processing(pipe) && (!dt_pipe_is_screen(pipe) || dt_pipe_status(pipe) == DT_DEV_PIXELPIPE_RUNNING);
}

static gboolean _host_readable(const dt_halide_buffer_t *image)
{
  const halide_buffer_t *const b = &image->buffer;
  return b->host && !(b->flags & halide_buffer_flag_device_dirty);
}

const dt_halide_backend_t *dt_dev_pixelpipe_reader(const dt_dev_pixelpipe_t *pipe,
                                                   const dt_halide_buffer_t *image)
{
  return _host_readable(image) ? dt_halide_backend(NULL) : pipe->halide;
}

static gboolean _on_device(const dt_pipe_pixels_t *image)
{
  return image->pixels->buffer.device != 0;
}

void *dt_dev_pixelpipe_host(dt_dev_pixelpipe_t *pipe, dt_halide_buffer_t *buffer)
{
  void *const pixels = dt_halide_host(buffer);
  if(!pixels && buffer->buffer.device) pipe->device_error = TRUE;
  return pixels;
}

static gboolean _halide_output(dt_dev_pixelpipe_t *pipe, dt_pipe_pixels_t *image,
                               const dt_iop_roi_t *roi)
{
  image->pixels = dt_halide_alloc_image(pipe->halide, roi, &image->format);
  if(!image->pixels) pipe->device_error = TRUE;
  return image->pixels != NULL;
}

static dt_hash_t _histogram_key(dt_dev_pixelpipe_iop_t *piece)
{
  dt_hash_t key = dt_dev_pixelpipe_piece_hash(piece, &piece->processed_roi_in, FALSE);
  const dt_iop_colorspace_type_t input = piece->plan.input_cst;
  key = dt_hash(key, &input, sizeof(input));
  key = dt_hash(key, &piece->histogram_bins, sizeof(piece->histogram_bins));
  key = dt_hash(key, &piece->histogram_cst, sizeof(piece->histogram_cst));
  return dt_hash(key, &piece->histogram_middle_grey, sizeof(piece->histogram_middle_grey));
}

static dt_halide_call_t _reader(dt_dev_pixelpipe_t *pipe, const dt_pipe_pixels_t *image)
{
  return (dt_halide_call_t){ dt_dev_pixelpipe_reader(pipe, image->pixels), &image->pixels->buffer,
                             .profile_tables = &pipe->profile_tables };
}

static gboolean _collect_histogram(dt_dev_pixelpipe_iop_t *piece, const dt_pipe_pixels_t *image,
                                   gboolean *collected)
{
  if(!piece->plan.preview_histogram) return TRUE;
  const dt_hash_t key = _histogram_key(piece);
  if(key != DT_INVALID_HASH && piece->histogram_hash == key && !piece->pipe->nocache) return TRUE;
  piece->histogram_hash = DT_INVALID_HASH;

  const dt_halide_call_t reader = _reader(piece->pipe, image);
  const int err = dt_histogram_collect(reader, piece->histogram_bins, &piece->histogram_stats,
                                       piece->plan.input_cst, piece->histogram_cst,
                                       &piece->histogram, piece->histogram_max,
                                       piece->histogram_middle_grey ? piece->pipe->work_profile_info : NULL);
  if(err)
  {
    if(dt_halide_on_device(reader.backend)) piece->pipe->device_error = TRUE;
    return FALSE;
  }
  piece->histogram_hash = key;
  *collected = TRUE;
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
  GSList *readouts; // module identities only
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
  g_slist_free(request->readouts);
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

// the worker can outlive the GTK samples in this request
void dt_dev_pixelpipe_capture_observations(dt_develop_t *dev, dt_dev_pixelpipe_t *pipe)
{
  const gboolean preview = dt_pipe_is_preview(pipe);
  GSList *const live = preview ? darktable.lib->proxy.colorpicker.live_samples : NULL;
  const unsigned int capacity = 1 + g_slist_length(live);
  dt_dev_measurements_t *const request =
    g_malloc0(sizeof(*request) + capacity * sizeof(dt_picker_selection_t));
  dt_atomic_set_int(&request->refs, 1);
  for(const GList *n = g_list_last(dev->iop); n; n = n->prev)
  {
    const dt_iop_module_t *const m = n->data;
    const gboolean panel = (m->readout_pipe & pipe->type)
      && (m == dev->gui_module || (m->expanded && (!m->widget || gtk_widget_get_mapped(m->widget))));
    if(panel || (!preview && m->request_first_open && !dev->altered_at_load))
      request->readouts = g_slist_prepend(request->readouts, (gpointer)m);
    if(preview && m->preview_measurement)
      request->queries = g_slist_prepend(request->queries, g_bytes_ref(m->preview_measurement));
  }
  if(preview && dt_iop_color_picker_is_visible(dev))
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

  if(preview)
    darktable.lib->proxy.histogram.capture(darktable.lib->proxy.histogram.module, &request->scope);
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
  if(request) dt_atomic_incr_int(&request->refs);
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
  // the selection can change between publication and delivery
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
      if(module->histogram && !g_slist_find(obs->request->readouts, module))
        dt_iop_cleanup_histogram(module, NULL);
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

static gboolean _pick(const dt_dev_observations_t *obs, const dt_dev_pixelpipe_iop_t *piece,
                      const dt_pipe_pixels_t *image, const dt_iop_roi_t *roi,
                      const dt_pixelpipe_picker_source_t source, lib_colorpicker_stats result)
{
  for_four_channels(c)
  {
    result[DT_PICK_MIN][c] = FLT_MAX;
    result[DT_PICK_MAX][c] = -FLT_MAX;
    result[DT_PICK_MEAN][c] = 0.f;
  }
  int box[4];
  const dt_picker_selection_t *const sample = obs->request->samples;
  if(dt_color_picker_box(piece, roi, sample, source, box)) return TRUE;

  const dt_iop_colorspace_type_t cst = image->format.cst;

  const dt_iop_order_iccprofile_info_t *const profile = piece->plan.profile;
  dt_print_pipe(DT_DEBUG_PIPE | DT_DEBUG_PICKER,
                source == PIXELPIPE_PICKER_INPUT ? "pixelpipe IN picker" : "pixelpipe OUT picker",
                piece->pipe, piece->module, roi, NULL,
                "%s -> %s, %sbox %d/%d -- %d/%d", dt_iop_colorspace_to_name(cst),
                dt_iop_colorspace_to_name(obs->request->cst), sample->denoise ? "denoised " : "",
                box[0], box[1], box[2], box[3]);

  const dt_halide_call_t reader = _reader(piece->pipe, image);
  const int err = dt_color_picker_collect(reader, &image->format,
                                          box, sample->denoise, result, obs->request->cst, profile);
  if(err && dt_halide_on_device(reader.backend)) piece->pipe->device_error = TRUE;
  return !err;
}

static gboolean _pick_module(dt_dev_observations_t *obs, const dt_dev_pixelpipe_iop_t *piece,
                             const dt_pipe_pixels_t *input, const dt_pipe_pixels_t *output)
{
  obs->picked = _pick(obs, piece, input, &piece->processed_roi_in, PIXELPIPE_PICKER_INPUT, obs->input)
    && (!obs->request->samples->pick_output
        || _pick(obs, piece, output, &piece->processed_roi_out, PIXELPIPE_PICKER_OUTPUT, obs->output));
  return obs->picked;
}

// the image, layers and observations are accepted or discarded together
typedef struct dt_pipe_outputs_t
{
  GSList *layers;
  dt_dev_observations_t *observations;
  const dt_dev_pixelpipe_iop_t *piece, *first;
  dt_iop_roi_t roi;
  const float *pixels;
  float *scratch;
  float *seen;
  float *inks;
} dt_pipe_outputs_t;

static void _measure_preview(dt_develop_t *dev, dt_dev_pixelpipe_t *pipe,
                             const dt_iop_buffer_dsc_t *dsc, const dt_pipe_outputs_t *readout)
{
  dt_dev_observations_t *const obs = readout->observations;
  const dt_dev_measurements_t *const request = obs->request;
  const dt_iop_roi_t *const roi = &readout->roi;
  const dt_color_encoding_t *const view = &pipe->view_encoding;
  const dt_iop_order_iccprofile_info_t *const profile =
    dt_ioppr_add_profile_info_for_content(dev, view->type, view->filename,
                                         view->profile, INTENT_RELATIVE_COLORIMETRIC);
  const dt_iop_order_iccprofile_info_t *const scope = dt_ioppr_get_scope_profile_info(dev, &pipe->delivery);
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
    result->device_channels = readout->inks
      && dt_color_picker_values(dsc, readout->inks, roi, box, sample->denoise, result->device)
      ? dt_color_proof_channels(&pipe->delivery, &pipe->resolved_proof) : 0;
    if(profile && gtk_profile && gtk_profile != profile)
      dt_ioppr_transform_image_colorspace_rgb(result->display[0], result->display[0], DT_PICK_N, 1,
                                              profile, gtk_profile, "picker swatch");
  }
  obs->scope.peak = pipe->delivery.target.peak;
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
        && piece->region != DT_DEV_REGION_FULL_FILTER
        && (!piece->plan.readout || piece->readout_source == DT_DEV_READOUT_PREVIEW_INPUT)
        && !((piece->module->flags() & IOP_FLAGS_WRITE_RASTER)
             && (piece->plan.raster_ids || piece->pipe->store_all_raster_masks))
        && !piece->plan.display
        && piece != piece->pipe->detail_source;
}

gboolean dt_dev_piece_shutdown(const dt_dev_pixelpipe_iop_t *piece, const gboolean test)
{
  dt_dev_pixelpipe_t *const pipe = piece->pipe;
  return test && dt_atomic_get_int(&pipe->shutdown) != DT_DEV_PIXELPIPE_STOP_NO && !_attempt_live(pipe);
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
  return d && (d->mask_mode & DEVELOP_MASK_ENABLED)
         && (d->blend_cst != DEVELOP_BLEND_CS_RAW || piece->plan.format.channels == 1);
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

/* whether a module has to hand on the gamut warning that colorout wrote to
 * the fourth channel. few would: they clip it, or their blending puts the
 * opacity there. modules that move or scale the picture take it along with
 * the colors, and a mask view replaces it */
static gboolean _carries_marks(const dt_dev_pixelpipe_iop_t *piece,
                               const dt_iop_roi_t *roi_in,
                               const dt_iop_roi_t *roi_out)
{
  const dt_iop_module_t *module = piece->module;
  return dt_pipe_gamut_marks(piece->pipe)
    && piece->pipe->mask_display == DT_DEV_PIXELPIPE_DISPLAY_NONE
    && !dt_iop_module_is(module, "gamma")
    && piece->iop_order > piece->pipe->colorout_order
    && !(module->operation_tags() & IOP_TAG_DISTORT)
    && roi_in->scale == roi_out->scale;
}


static void _request_raster(const dt_dev_pixelpipe_iop_t *sink, const char *op,
                            const int instance, const dt_mask_id_t id)
{
  dt_dev_pixelpipe_iop_t *const src = dt_dev_pixelpipe_raster_source(sink, op, instance);
  if(!src) return;
  src->plan.raster_sink = sink;
  if(!g_slist_find(src->plan.raster_ids, GINT_TO_POINTER(id)))
    src->plan.raster_ids = g_slist_prepend(src->plan.raster_ids, GINT_TO_POINTER(id));
}

static gboolean _request_mask_inputs(const dt_masks_point_group_t *pt,
                                     const dt_masks_form_t *form,
                                     const dt_masks_form_t *owner, void *sink)
{
  dt_dev_pixelpipe_iop_t *const piece = sink;
  if(pt->refinement.enabled && !feqf(pt->refinement.details, 0.f, 1e-6))
    piece->pipe->detail_sink = piece;
  if(form && (form->type & DT_MASKS_RASTER) && form->points)
  {
    const dt_masks_point_raster_t *const ref = form->points->data;
    _request_raster(piece, ref->source, ref->instance, ref->id);
  }
  return FALSE;
}

static int _window_mask(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  return call->backend->copy_window(call->input, 0, 0, call->output);
}

// a distortion can request padding outside the delivered frame
static dt_iop_roi_t _cover(const dt_iop_roi_t *frame, const dt_iop_roi_t *window)
{
  const int x = MIN(frame->x, window->x), y = MIN(frame->y, window->y);
  const int right = MAX(frame->x + frame->width, window->x + window->width);
  const int bottom = MAX(frame->y + frame->height, window->y + window->height);
  return (dt_iop_roi_t){ x, y, right - x, bottom - y, window->scale };
}

// finalscale can round a delivery to fewer rows than the sensor supplied.
// map the frame and the requested window through the same geometry so a
// neighborhood and a whole-image statistic agree on the image boundaries
static const dt_iop_roi_t *_plan_regions(dt_dev_pixelpipe_t *pipe, dt_dev_pixelpipe_iop_t *last,
                                          const dt_dev_render_request_t *request)
{
  const dt_iop_roi_t *output = &request->roi;
  int margin = request->filter_margin;
  gboolean bounded = margin > 0;
  dt_iop_roi_t frame = { 0, 0, dt_dev_scaled_size(pipe->processed_width, output->scale),
                         dt_dev_scaled_size(pipe->processed_height, output->scale), output->scale };
  for(dt_dev_pixelpipe_iop_t *p = last; p; p = p->plan.previous)
  {
    dt_iop_roi_t *const in = &p->processed_roi_in;
    p->processed_roi_out = *in = *output;
    p->plan.distort_mask = p->process_mask;
    p->plan.domain = _cover(&frame, output);
    const gboolean filter = p->region == DT_DEV_REGION_FILTER || p->region == DT_DEV_REGION_FULL_FILTER;
    if(p->region == DT_DEV_REGION_WHOLE)
    {
      // an image-wide estimate and its inputs must be independent of the viewport
      frame = *in = p->plan.domain;
      bounded = FALSE;
    }
    else if(filter)
    {
      frame = p->plan.domain;
      if(p->region == DT_DEV_REGION_FULL_FILTER)
        *in = frame;
      else
        p->module->modify_roi_in(p->module, p, output, in);
      if(bounded)
      {
        // each filter can use the border already requested by its consumers
        const int left = output->x - in->x, top = output->y - in->y;
        const int right = in->width - output->width - left;
        const int bottom = in->height - output->height - top;
        const int radius = MAX(MAX(left, right), MAX(top, bottom));
        if(radius > margin) *in = dt_iop_window_input(p, output, margin);
        margin -= MIN(radius, margin);
      }
    }
    else if(p->region == DT_DEV_REGION_WARP)
    {
      // the bounding box of a warp's taps is not a crop of the source image
      p->module->modify_roi_in(p->module, p, output, in);
      frame = dt_dev_piece_input_grid(p, in->scale);
    }
    else
    {
      const gboolean complete = !memcmp(output, &p->plan.domain, sizeof(*output));
      // legacy geometry callbacks can change piece state. Bind the requested window last
      if(!complete && dt_iop_module_modifies_roi_in(p->module))
      {
        frame = p->plan.domain;
        p->module->modify_roi_in(p->module, p, &p->plan.domain, &frame);
      }
      p->module->modify_roi_in(p->module, p, output, in);
      if(complete) frame = *in;
    }
    if(!p->plan.distort_mask && (filter || p->region == DT_DEV_REGION_WINDOW || p->region == DT_DEV_REGION_WHOLE)
       && memcmp(output, in, sizeof(*in)))
      p->plan.distort_mask = _window_mask;
    if((darktable.unmuted & DT_DEBUG_PIPE)
       && (filter || p->region == DT_DEV_REGION_WHOLE || dt_iop_module_modifies_roi_in(p->module)))
    {
      const gboolean modified = memcmp(output, &p->processed_roi_in, sizeof(*output));
      dt_print_pipe(DT_DEBUG_PIPE, modified ? "modified roi IN" : "identical roi IN",
                    pipe, p->module, output, &p->processed_roi_in);
    }
    output = &p->processed_roi_in;
  }
  return output;
}

static gboolean _source_gamma(const dt_dev_pixelpipe_t *pipe, const dt_iop_roi_t *roi)
{
  return roi->scale != 1.f && pipe->image.colorspace != DT_IMAGE_COLORSPACE_NONE;
}

// a shared shape can change independently of the module parameters
static dt_hash_t _hash_shapes(dt_hash_t hash, GList *forms, const dt_mask_id_t id)
{
  dt_masks_form_t *const group = dt_masks_get_from_id_ext(forms, id);
  return group ? dt_masks_group_hash_ext(hash, group, forms) : hash;
}

static dt_hash_t _blend_key(dt_dev_pixelpipe_iop_t *piece, const dt_hash_t geometry)
{
  const dt_develop_blend_params_t *const bp = piece->blendop_data;
  const dt_dev_blend_view_t *const view = &piece->plan.blend_view;
  const dt_hash_t bypass = dt_masks_refine_bypass_hash(&piece->refine_bypass);
  dt_hash_t hash = dt_hash(piece->plan.operation, bp, sizeof(*bp));
  hash = dt_hash(hash, &bypass, sizeof(bypass));
  if(bp->mask_mode & (DEVELOP_MASK_MASK | DEVELOP_MASK_FLEXI))
  {
    const dt_mask_id_t group = dt_develop_blend_mask_group_id(piece->module, bp);
    const dt_hash_t shapes = _hash_shapes(DT_INITHASH, piece->pipe->forms, group);
    hash = dt_hash(hash, &shapes, sizeof(shapes));
    const gboolean flexi = (bp->mask_mode & DEVELOP_MASK_FLEXI) != 0;
    const dt_hash_t key = dt_hash(geometry, &flexi, sizeof(flexi));
    piece->plan.drawn_grid = dt_hash(key, &piece->processed_roi_out.scale, sizeof(float));
  }
  return dt_hash(hash, view, sizeof(*view));
}

static gboolean _keep_scaled_image(const dt_dev_pixelpipe_iop_t *piece)
{
  if(piece->region != DT_DEV_REGION_SCALE || !piece->plan.next) return FALSE;
  // the resampler needs one horizontal pass at the native height
  const dt_iop_roi_t *const in = &piece->processed_roi_in;
  const dt_iop_roi_t *const out = &piece->plan.domain;
  const size_t native = (size_t)in->width * in->height;
  const size_t rows = (size_t)out->width * in->height;
  const size_t scaled = (size_t)out->width * out->height;
  return rows + scaled <= native;
}

static void _plan_retention(dt_dev_pixelpipe_t *pipe, dt_dev_pixelpipe_iop_t *last,
                            const dt_iop_module_t *picker)
{
  const dt_iop_module_t *const edit = picker ? picker : pipe->edit ? pipe->edit->module : pipe->view.focus;
  const dt_iop_roi_t *const roi = last ? &last->processed_roi_out : NULL;
  const gboolean window = last && memcmp(roi, &last->plan.domain, sizeof(*roi));
  const gboolean moving = window && !pipe->view.interactive && memcmp(roi, &pipe->settled, sizeof(*roi));
  dt_dev_pixelpipe_iop_t *prepared = NULL, *input = NULL;
  for(dt_dev_pixelpipe_iop_t *p = last; p; p = p->plan.previous)
  {
    const dt_dev_pixelpipe_iop_t *const previous = p->plan.previous;
    const gboolean complete = previous && window
      && !memcmp(&previous->processed_roi_out, &previous->plan.domain, sizeof(dt_iop_roi_t));
    // a pan can reuse the entire prefix before a whole-image operation,
    // even when the last edited module was much earlier in the chain
    if(!input && (p->module == edit || (moving && complete)))
    {
      input = p;
      prepared = NULL;
    }
    if(!previous || pipe->view.interactive || !dt_pipe_is_canvas(pipe)) continue;

    // the native input to the scaler also serves other sampling grids
    if(p->region == DT_DEV_REGION_SCALE || (!prepared && complete)) prepared = p;
  }
  if(input && input != prepared)
    input->plan.retain_input = pipe->view.interactive ? DT_PIPECACHE_DRAG : DT_PIPECACHE_EDIT;
  if(!prepared) return;
  if(window && _keep_scaled_image(prepared))
  {
    const gboolean crop = memcmp(&prepared->processed_roi_out, &prepared->plan.domain, sizeof(dt_iop_roi_t));
    prepared->processed_roi_out = prepared->plan.domain;
    prepared = prepared->plan.next;
    prepared->plan.crop_input = crop;
  }
  prepared->plan.retain_input = DT_PIPECACHE_PREPARED;
}

static dt_dev_pixelpipe_iop_t *_plan_request(dt_dev_pixelpipe_t *pipe, const dt_develop_t *dev,
                                              const dt_dev_render_request_t *request,
                                              const dt_iop_module_t *picker, GSList *readouts)
{
  pipe->plan_complete = FALSE;
  pipe->missing_input = FALSE;
  pipe->detail_sink = NULL;
  pipe->detail_source = NULL;
  dt_dev_pixelpipe_iop_t *last = NULL;
  dt_iop_buffer_dsc_t format;
  _source_format(pipe, &format);
  dt_hash_t hash = _source_key(pipe, &format);
  // interpolation tables are immutable for the lifetime of the process
  hash = dt_hash(hash, &pipe->scale_filter, sizeof(pipe->scale_filter));
  hash = dt_hash(hash, &pipe->warp_filter, sizeof(pipe->warp_filter));
  const dt_hash_t input = dt_ioppr_profile_key(pipe->input_profile_info);
  const dt_hash_t work = dt_ioppr_profile_key(pipe->work_profile_info);
  pipe->output_profile_key = dt_ioppr_profile_key(pipe->output_profile_info);
  pipe->image_profile_key = dt_ioppr_profile_key(pipe->image_profile_info);
  hash = dt_hash(hash, &input, sizeof(input));
  hash = dt_hash(hash, &work, sizeof(work));
  // a new decode can replace the source under the same image id and layout
  hash = dt_hash(hash, &pipe->decode_id, sizeof(pipe->decode_id));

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
    if(last) last->plan.next = piece;
    last = piece;
    if(piece->detail_roi) pipe->detail_source = piece;
    if(piece->module == pipe->view.display_owner && dt_pipe_is_full(pipe))
      piece->plan.display = pipe->view.operation_display;
    const dt_develop_blend_params_t *const bp = piece->blendop_data;
    if(!bp) continue;
    // a detail threshold also applies to uniform blending
    if((bp->mask_mode & DEVELOP_MASK_ENABLED) && !feqf(bp->details, 0.f, 1e-6))
      pipe->detail_sink = piece;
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
    if(bp->mask_mode & (DEVELOP_MASK_MASK | DEVELOP_MASK_FLEXI))
    {
      const dt_mask_id_t group = dt_develop_blend_mask_group_id(piece->module, bp);
      dt_masks_group_walk(pipe->forms, dt_masks_get_from_id_ext(pipe->forms, group),
                          _request_mask_inputs, piece);
    }
  }

  if(!pipe->detail_sink) pipe->detail_source = NULL;
  if(request)
  {
    const dt_iop_roi_t *const source = _plan_regions(pipe, last, request);
    if(!pipe->nocache) _plan_retention(pipe, last, picker);
    const gboolean gamma = _source_gamma(pipe, source);
    hash = dt_hash(hash, &gamma, sizeof(gamma));
  }
  pipe->source_key = hash;

  // profile boundaries follow the committed instance order even when an
  // export filter omits a conversion
  const dt_iop_order_iccprofile_info_t *profile = pipe->input_profile_info;
  const dt_iop_order_iccprofile_info_t *work_profile = NULL;
  dt_hash_t geometry = pipe->source_key;
  for(GList *it = pipe->nodes; it; it = it->next)
  {
    dt_dev_pixelpipe_iop_t *const piece = it->data;
    dt_iop_module_t *const module = piece->module;
    dt_dev_pixelpipe_plan_t *const plan = &piece->plan;
    plan->input = hash;
    plan->geometry = geometry;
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
        piece->plan.domain = piece->processed_roi_out = piece->buf_out;
      }
      piece->dsc_in = format;
      if(piece->resolve) piece->resolve(piece, &piece->dsc_in);
      plan->input_cst = module->input_colorspace(module, pipe, piece);
      plan->format = piece->dsc_in;
      module->output_format(module, pipe, piece, &plan->format);
      plan->bpp = dt_iop_buffer_dsc_to_bpp(&plan->format);
      plan->blend_cst = _transform_for_blend(module, piece)
        ? dt_develop_blend_colorspace(piece, plan->format.cst) : IOP_CS_NONE;
      format = plan->format;
      if(plan->blend_cst != IOP_CS_NONE) format.cst = plan->blend_cst;

      hash = dt_hash(hash, &piece->hash, sizeof(piece->hash));
      hash = dt_hash(hash, &piece->multi_priority, sizeof(piece->multi_priority));
      hash = dt_hash(hash, piece->resolved, piece->resolved_size);
      if(plan->display) hash = dt_hash(hash, &plan->display, sizeof(plan->display));
      // a crop can change a statistic or the available support for the same visible window
      if(request && piece->region != DT_DEV_REGION_EXACT && piece->region != DT_DEV_REGION_POINTWISE)
        hash = dt_hash(hash, &piece->processed_roi_in, sizeof(piece->processed_roi_in));
      if(request && piece == pipe->detail_source)
        hash = dt_hash(hash, piece->detail_roi, sizeof(*piece->detail_roi));
      // retouch and spots consume their own shapes during processing
      const dt_develop_blend_params_t *const bp = piece->blendop_data;
      if(bp && bp->mask_id && (module->flags() & IOP_FLAGS_NO_MASKS))
        hash = _hash_shapes(hash, pipe->forms, bp->mask_id);

      if(colorout)
      {
        hash = dt_hash(hash, &pipe->output_profile_key, sizeof(pipe->output_profile_key));
        hash = dt_hash(hash, &pipe->colorout_encoding, sizeof(pipe->colorout_encoding));
      }

      plan->operation = hash;
      // drawn shapes follow the same inclusive point transforms as the rasterizer
      if(module->distort_transform || module->distort_backtransform)
      {
        geometry = dt_hash(geometry, &piece->hash, sizeof(piece->hash));
        geometry = dt_hash(geometry, piece->resolved, piece->resolved_size);
        geometry = dt_hash(geometry, &piece->buf_in, sizeof(piece->buf_in));
        geometry = dt_hash(geometry, &piece->buf_out, sizeof(piece->buf_out));
      }
      if(plan->blend_cst != IOP_CS_NONE) hash = _blend_key(piece, geometry);
      plan->picker = dt_pipe_is_preview(pipe) && module == picker;
      const gboolean requested = g_slist_find(readouts, module) != NULL;
      const dt_dev_readout_source_t source = piece->readout_source;
      if(requested && dt_pipe_is_preview(pipe) && source == DT_DEV_READOUT_PREVIEW_GEOMETRY)
        plan->info = g_bytes_new(NULL, 0);
      plan->readout = dev->gui_attached
        && ((dt_pipe_is_full(pipe) && (source == DT_DEV_READOUT_FULL
                                       || (requested && source == DT_DEV_READOUT_FULL_PANEL)
                                       || (requested && source == DT_DEV_READOUT_FULL_IMAGE
                                           && !pipe->view.display && !pipe->view.operation_display)))
            || (dt_pipe_is_preview(pipe) && requested
                && (source == DT_DEV_READOUT_PREVIEW || source == DT_DEV_READOUT_PREVIEW_INPUT)));
      plan->preview_histogram = dt_pipe_is_preview(pipe) && requested && piece->histogram_bins;
    }
    plan->output = hash;
  }
  return last;
}

dt_dev_pixelpipe_iop_t *dt_dev_pixelpipe_plan(dt_dev_pixelpipe_t *pipe,
                                              const dt_develop_t *dev,
                                              const dt_iop_module_t *picker)
{
  return _plan_request(pipe, dev, NULL, picker, NULL);
}

static dt_hash_t _region_hash(const dt_dev_pixelpipe_t *pipe, dt_hash_t hash,
                              const dt_iop_roi_t *roi)
{
  if(!roi) return hash;
  // a nested image may be replayed on CPU. Its parent already identifies the execution target
  if(!pipe->nested) hash = dt_hash(hash, &pipe->halide, sizeof(pipe->halide));
  hash = dt_hash(hash, &pipe->type, sizeof(pipe->type));
  const gboolean details = pipe->detail_sink != NULL;
  hash = dt_hash(hash, &details, sizeof(details));
  hash = dt_hash(hash, &pipe->view.late_scaling, sizeof(pipe->view.late_scaling));
  return dt_hash(hash, roi, sizeof(*roi));
}

static gboolean _whole_source(const dt_dev_pixelpipe_t *pipe, const dt_iop_roi_t *roi)
{
  return roi->scale == 1.f && !roi->x && !roi->y && roi->width == pipe->iwidth
    && roi->height == pipe->iheight && dt_check_aligned(pipe->input);
}

// a conversion replaces this consumer's reference. The original can still
// be needed by a blend, another frame or a retry
static gboolean _convert(dt_dev_pixelpipe_iop_t *piece, dt_pipe_pixels_t *image,
                         const dt_iop_roi_t *roi, const dt_iop_colorspace_type_t target,
                         const gboolean gpu, const gboolean inplace)
{
  dt_iop_colorspace_type_t *const space = &image->format.cst;
  if(*space == target || *space == IOP_CS_RAW || target == IOP_CS_RAW) return TRUE;
  dt_dev_pixelpipe_t *const pipe = piece->pipe;
  const dt_iop_order_iccprofile_info_t *const profile = pipe->work_profile_info;
  const gboolean device = gpu && dt_halide_matrix_profile(profile) && dt_halide_lab_pair(*space, target);
  const dt_halide_backend_t *const backend = device ? pipe->halide : dt_halide_backend(NULL);
  // the private host output already occupies its destination slot
  dt_halide_buffer_t *const converted = inplace && !device ? dt_halide_ref(image->pixels)
                                                          : dt_halide_alloc(backend, roi);
  if(!converted)
  {
    if(device) pipe->device_error = TRUE;
    return FALSE;
  }
  if(device)
  {
    const dt_halide_call_t call = { backend, &image->pixels->buffer, &converted->buffer,
                                    .profile_tables = &pipe->profile_tables };
    dt_print_pipe(DT_DEBUG_PIPE, "convert Halide", pipe, piece->module, roi, roi,
                  "%s, %s -> %s", dt_halide_name(backend), dt_iop_colorspace_to_name(*space),
                  dt_iop_colorspace_to_name(target));
    if(dt_halide_lab(&call, profile, target == IOP_CS_LAB))
    {
      dt_halide_free(converted);
      pipe->device_error = TRUE;
      return FALSE;
    }
    *space = target;
  }
  else
  {
    const float *const input = dt_dev_pixelpipe_host(pipe, image->pixels);
    if(!input)
    {
      dt_halide_free(converted);
      return FALSE;
    }
    dt_ioppr_transform_image_colorspace(piece->module, input, (float *)converted->buffer.host,
                                        roi->width, roi->height, *space, target, space,
                                        dt_ioppr_get_pipe_work_profile_info(pipe));
    converted->buffer.flags = halide_buffer_flag_host_dirty;
  }
  dt_halide_free(image->pixels);
  image->pixels = converted;
  return TRUE;
}

static gboolean _missing_raster(const dt_dev_pixelpipe_iop_t *piece)
{
  for(const GSList *id = piece->plan.raster_ids; id; id = id->next)
    if(!g_hash_table_contains(piece->raster_masks, id->data)) return TRUE;
  return FALSE;
}

static dt_hash_t _image_key(const dt_dev_pixelpipe_iop_t *piece)
{
  return dt_dev_pixelpipe_piece_hash(piece, &piece->processed_roi_out, TRUE);
}

dt_hash_t dt_dev_readout_key(const dt_dev_pixelpipe_iop_t *piece)
{
  if(!piece->guide)
    return _region_hash(piece->pipe, piece->plan.operation, &piece->processed_roi_out);
  dt_hash_t key = dt_dev_pixelpipe_piece_hash(piece, &piece->processed_roi_in, FALSE);
  key = dt_hash(key, &piece->plan.input_cst, sizeof(piece->plan.input_cst));
  return dt_hash(key, &piece->guide, sizeof(piece->guide));
}

typedef enum dt_pipe_stage_t
{
  DT_PIPE_INPUT,
  DT_PIPE_OPERATION,
  DT_PIPE_RESULT
} dt_pipe_stage_t;

typedef struct dt_pipe_range_t
{
  dt_dev_pixelpipe_iop_t *first, *last;
  dt_pipe_stage_t stage;
} dt_pipe_range_t;

// a cached delivery can still have missing observations. Their endpoints
// bound the part of the ordered plan that needs to run
static dt_pipe_range_t _required_range(dt_dev_pixelpipe_t *pipe, dt_dev_observations_t *obs)
{
  const dt_dev_pixelpipe_iop_t *const details = pipe->detail_source;
  if(pipe->scharr.data && (!details || pipe->nocache
     || pipe->scharr.hash != dt_dev_pixelpipe_piece_hash(details, details->detail_roi, TRUE)))
    dt_dev_clear_scharr_mask(pipe);

  GHashTable *const previous = g_steal_pointer(&pipe->coverage);
  dt_pipe_range_t range = { 0 };
  for(GList *n = pipe->nodes; n; n = n->next)
  {
    dt_dev_pixelpipe_iop_t *const p = n->data;
    const dt_dev_pixelpipe_iop_t *const input = p->plan.previous;
    if(p->plan.retain_input && !pipe->nocache)
      pipe->cache.retain[p->plan.retain_input] =
        input ? _image_key(input) : _region_hash(pipe, pipe->source_key, &p->processed_roi_in);

    const gboolean raster = (p->plan.raster_ids || pipe->store_all_raster_masks)
      && dt_dev_pixelpipe_writes_raster(p);
    const dt_hash_t key = dt_dev_pixelpipe_piece_hash(p, &p->processed_roi_out, TRUE);
    if(p->raster_bytes && (!raster || p->raster_hash != key)) _discard_rasters(p);
    const dt_develop_blend_params_t *const bp = p->blendop_data;
    _discard_drawn(p);
    if(p->plan.active && (p->plan.drawn_grid || (!pipe->nocache && bp && bp->mask_id)))
      dt_masks_prepare_drawn(p, previous);
    if(p->readout && (!p->plan.readout || pipe->nocache || p->readout->hash != dt_dev_readout_key(p)))
      g_clear_pointer(&p->readout, dt_dev_readout_free);

    if(!p->plan.active || range.stage == DT_PIPE_RESULT) continue;
    const dt_preview_query_t *const query = obs ? _query(obs, p->module) : NULL;
    const gboolean readout = p->plan.readout && !p->readout;
    const gboolean missing = pipe->nocache || (p == details && !pipe->scharr.data)
      || (raster && (pipe->store_all_raster_masks || _missing_raster(p)))
      || p->plan.blend_view.mask || p->plan.blend_view.raster;
    if(!missing && !readout && !p->plan.picker && !query
       && (!p->plan.preview_histogram || p->histogram_hash == _histogram_key(p))) continue;

    if(!range.first) range.first = p;
    range.last = p;
    const gboolean output = (query && query->output) || (p->plan.picker && obs->request->samples->pick_output)
      || (readout && p->readout_source != DT_DEV_READOUT_PREVIEW_INPUT);
    range.stage = missing || !obs ? DT_PIPE_RESULT : output ? DT_PIPE_OPERATION : DT_PIPE_INPUT;
  }
  if(previous) g_hash_table_unref(previous);
  return range;
}

// the output layers and histograms have their own lifetime. Preview
// hover still needs the original raster planes after publication
static void _finish_auxiliary(dt_dev_pixelpipe_t *pipe, const dt_dev_pixelpipe_iop_t *first,
                              const gboolean complete)
{
  const gboolean discard = !complete || pipe->mask_display;
  if(!discard && !pipe->nocache) return;

  // a two-slot render can still supply an analysis to GTK. Only the
  // suffix computed with a missing input has no valid analysis key
  gboolean missing_input = FALSE;
  _discard_all_drawn(pipe);
  // cancellation cannot invalidate an accepted prefix that the attempt skipped
  gboolean touched = pipe->device_error || pipe->nocache || pipe->mask_display;
  if(pipe->device_error || pipe->nocache) dt_halide_clear_tables(&pipe->profile_tables);
  for(GList *n = pipe->nodes; n; n = n->next)
  {
    dt_dev_pixelpipe_iop_t *const p = n->data;
    if(p == first) touched = TRUE;
    if(!touched) continue;
    if(p == pipe->detail_source) dt_dev_clear_scharr_mask(pipe);
    if(pipe->device_error || pipe->nocache)
    {
      for(GSList *l = p->tables; l; l = l->next) dt_halide_release_device(l->data);
      g_clear_pointer(&p->arguments.values, g_ptr_array_unref);
      if(p->release_device) p->release_device(p);
    }
    p->histogram_hash = DT_INVALID_HASH;
    g_clear_pointer(&p->readout, dt_dev_readout_free);
    if(discard || missing_input) p->analysis_hash = DT_INVALID_HASH;
    if(pipe->missing_input && _missing_raster(p)) missing_input = TRUE;
    if(discard || !dt_pipe_is_preview(pipe)) _discard_rasters(p);
  }
}

// from the exported image to the screen. gamma is the last module and has
// clipped the output. everything is measured on the way, before the paper
// and the warnings, which only the screen gets
static gboolean _proof_output(dt_dev_pixelpipe_t *pipe, float *output, dt_pipe_outputs_t *readout)
{
  dt_develop_t *const dev = readout->piece->module->dev;
  const gboolean measure = readout->observations && !dev->gui_leaving;
  const gboolean pick = measure && readout->observations->request->count;
  const gboolean masked = pipe->mask_display != DT_DEV_PIXELPIPE_DISPLAY_NONE;
  const gboolean converts = dt_color_proof_converts(&pipe->delivery, &pipe->resolved_proof);
  const gboolean warn = pipe->gamut_warning.enabled && !masked;
  if(!measure && !warn && (masked || !converts)) return TRUE;

  const size_t npixels = (size_t)readout->roi.width * readout->roi.height;
  float *const pixels = masked ? readout->scratch : output;
  int8_t *fits = NULL;
  gboolean failed = TRUE;

  if(warn)
  {
    if(!(fits = dt_alloc_aligned(npixels))) goto done;
    // colorout's, for the image output
    DT_OMP_FOR()
    for(size_t k = 0; k < npixels; k++)
    {
      fits[k] = dt_color_fit_read(output[4*k+3]);
      output[4*k+3] = 1.f;
    }
  }
  if(converts)
  {
    if(measure && !(readout->seen = dt_alloc_align_float(4 * npixels))) goto done;
    if(pick && (pipe->delivery.separation.profile || pipe->resolved_proof.medium)
       && !(readout->inks = dt_alloc_align_float(4 * npixels))) goto done;
    dt_color_reproduction_t *reproduction =
      dt_color_reproduction_new(&pipe->delivery, &pipe->resolved_proof, &pipe->output_encoding,
                                pipe->view_encoding.profile, &pipe->gamut_warning);
    if(!reproduction)
    {
      dt_control_log(_("cannot apply the softproof profile"));
      goto done;
    }
    dt_color_reproduction_run(reproduction, pixels,
                              &(dt_color_readout_t){ .seen = readout->seen, .samples = readout->inks, .fits = fits }, npixels);
    dt_color_reproduction_free(reproduction);
  }
  if(measure) readout->pixels = readout->seen ? readout->seen : pixels;
  if(warn)
  {
    // too bright, too dark, too saturated. UI tones, authored as device
    // values of the window
    static const float schemes[][3][4] = {
      { { 0.0f, 0.0f, 0.0f, 1.0f }, { 1.0f, 1.0f, 1.0f, 1.0f }, { 0.5f, 0.5f, 0.5f, 1.0f } },
      { { 1.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f, 1.0f, 1.0f }, { 0.0f, 1.0f, 1.0f, 1.0f } },
      { { 0.371f, 0.434f, 0.934f, 1.0f }, { 0.512f, 0.934f, 0.371f, 1.0f }, { 0.934f, 0.700f, 0.371f, 1.0f } } };
    float DT_ALIGNED_ARRAY colors[3][4];
    memcpy(colors, schemes[pipe->gamut_colorscheme], sizeof(colors));
    dt_ioppr_device_to_view(dev, pipe, colors[0], 3, 1);
    DT_OMP_FOR()
    for(size_t k = 0; k < npixels; k++)
      if(fits[k] != DT_COLOR_FITS) copy_pixel(output + 4*k, colors[-fits[k] - 1]);
  }
  failed = FALSE;

done:
  dt_free_align(fits);
  return !failed;
}

static gboolean _load_pixels(dt_dev_pixelpipe_t *pipe, const dt_hash_t key, const size_t size,
                              dt_pipe_pixels_t *image)
{
  dt_halide_buffer_t *const hit = dt_dev_pixelpipe_cache_read(pipe, key, size, &image->format);
  if(!hit) return FALSE;
  image->pixels = dt_halide_ref(hit);
  // when the reuse point moves, only this reader still needs the old input
  dt_dev_pixelpipe_cache_t *const cache = &pipe->cache;
  if(cache->lastline >= DT_PIPECACHE_MIN && _retained_slot(cache, key) < 0)
  {
    _free_cacheline(cache, cache->lastline);
    cache->lastline = -1;
  }
  return TRUE;
}

static gboolean _reserve_host(dt_dev_pixelpipe_t *pipe, const dt_dev_pixelpipe_iop_t *producer,
                              const dt_iop_roi_t *roi, dt_pipe_pixels_t *image)
{
  const dt_hash_t key = producer ? _image_key(producer) : _region_hash(pipe, pipe->source_key, roi);
  dt_halide_buffer_t *const pixels = dt_dev_pixelpipe_cache_reserve(pipe, producer, key, roi, &image->format);
  if(!pixels) return FALSE;
  image->pixels = dt_halide_ref(pixels);
  return TRUE;
}

static void _store_pixels(dt_dev_pixelpipe_t *pipe, const dt_dev_pixelpipe_iop_t *piece,
                          const dt_hash_t key, const size_t size, const dt_pipe_pixels_t *image)
{
  if(!_on_device(image))
  {
    dt_dev_pixelpipe_cacheline_t *const slot = &pipe->cache.lines[pipe->cache.lastline];
    slot->dsc = image->format;
    if(pipe->mask_display) slot->hash = DT_INVALID_HASH;
  }
  else if(!pipe->nocache && !pipe->mask_display && _retained_slot(&pipe->cache, key) >= 0)
    _stage(pipe, piece, key, size, &image->format, dt_halide_ref(image->pixels));
}

static dt_halide_buffer_t *_source_pixels(dt_dev_pixelpipe_t *pipe, const dt_iop_roi_t *roi,
                                           const dt_iop_buffer_dsc_t *format, const gboolean device)
{
  dt_dev_pixelpipe_cache_t *const cache = &pipe->cache;
  dt_dev_decode_t *const d = cache->decode;
  if(!device || (!d && pipe->nocache)) return dt_halide_wrap(roi, pipe->input, format);

  const dt_hash_t key = dt_hash(_source_key(pipe, format), &pipe->halide, sizeof(pipe->halide));
  if(!d && cache->source_key != key) _release_source(cache);
  if(!cache->source)
  {
    if(d)
    {
      g_mutex_lock(&d->upload);
      if(!d->pixels)
      {
        dt_halide_buffer_t *const src = dt_halide_wrap(roi, pipe->input, format);
        if(halide_copy_to_device(NULL, &src->buffer, d->target->device()))
        {
          g_mutex_unlock(&d->upload);
          dt_halide_free(src);
          pipe->device_error = TRUE;
          return NULL;
        }
        src->buffer.host = NULL;
        d->pixels = src;
      }
      g_mutex_unlock(&d->upload);
    }
    cache->source = dt_halide_wrap(roi, pipe->input, format);
    if(d)
    {
      cache->source->buffer.device = d->pixels->buffer.device;
      cache->source->buffer.device_interface = d->pixels->buffer.device_interface;
      cache->source->buffer.flags = 0;
    }
    cache->source_key = key;
    cache->source_bytes = dt_iop_buffer_dsc_to_bpp(format) * roi->width * roi->height;
  }
  cache->source->buffer.host = (uint8_t *)pipe->input;
  return dt_halide_ref(cache->source);
}

static gboolean _read_source(dt_dev_pixelpipe_t *pipe, const dt_iop_roi_t *roi,
                             const gboolean device, dt_pipe_pixels_t *image)
{
  _source_format(pipe, &image->format);
  if(_whole_source(pipe, roi))
  {
    image->pixels = _source_pixels(pipe, roi, &image->format, device);
    return image->pixels != NULL;
  }

  const size_t bpp = dt_iop_buffer_dsc_to_bpp(&image->format);
  const dt_hash_t key = _region_hash(pipe, pipe->source_key, roi);
  const size_t size = bpp * roi->width * roi->height;
  if(_load_pixels(pipe, key, size, image)) return TRUE;

  const gboolean scaled = roi->scale != 1.f;
  if(scaled && (image->format.datatype != TYPE_FLOAT || image->format.channels != 4)) return FALSE;

  const dt_iop_roi_t in = { 0, 0, pipe->iwidth, pipe->iheight, 1.f };
  // use the resident sensor for each window. A single-use native crop
  // can take its rows directly from the decoder's host buffer
  const gboolean gpu = device && (scaled || !pipe->nocache);
  dt_halide_buffer_t *const src = _source_pixels(pipe, &in, &image->format, gpu);
  if(!src) return FALSE;
  if(!(gpu ? _halide_output(pipe, image, roi) : _reserve_host(pipe, NULL, roi, image)))
  {
    dt_halide_free(src);
    return FALSE;
  }
  const gboolean gamma = _source_gamma(pipe, roi);
  const dt_halide_call_t call = { gpu ? pipe->halide : dt_halide_backend(NULL),
                                  &src->buffer, &image->pixels->buffer };
  dt_print_pipe(DT_DEBUG_PIPE, "sample source", pipe, NULL, &in, roi,
                "%s, %s%s", dt_halide_name(call.backend), pipe->scale_filter->name, gamma ? ", gamma" : "");
  const int err = dt_interpolation_resample_source(pipe->scale_filter, &call, roi->scale, gamma);
  dt_halide_free(src);
  if(err && gpu) pipe->device_error = TRUE;
  if(!err) _store_pixels(pipe, NULL, key, size, image);
  return !err;
}

static gboolean _needs_tiling(dt_dev_pixelpipe_iop_t *piece)
{
  if(!_piece_may_tile(piece)) return FALSE;
  dt_iop_module_t *const module = piece->module;
  const dt_iop_roi_t *const in = &piece->processed_roi_in;
  const dt_iop_roi_t *const out = &piece->processed_roi_out;
  dt_develop_tiling_t t = { 0 };
  module->tiling_callback(module, piece, in, out, &t);
  if(piece->plan.blend_cst != IOP_CS_NONE)
  {
    dt_develop_tiling_t blend = { 0 };
    tiling_callback_blendop(module, piece, in, out, &blend);
    t.factor = MAX(t.factor, blend.factor);
    t.overhead = MAX(t.overhead, blend.overhead);
  }
  const size_t bpp = MAX(dt_iop_buffer_dsc_to_bpp(&piece->dsc_in), piece->plan.bpp);
  return !dt_tiling_piece_fits_host_memory(piece, MAX(in->width, out->width), MAX(in->height, out->height),
                                           bpp, t.factor, t.overhead);
}

// a final host result lives in a working slot until the presenter or encoder takes it
static gboolean _readback(dt_dev_pixelpipe_t *pipe, const dt_dev_pixelpipe_iop_t *producer,
                          const dt_iop_roi_t *roi, dt_pipe_pixels_t *image)
{
  if(_host_readable(image->pixels)) return TRUE;
  dt_pipe_pixels_t host = { .format = image->format };
  if(!_reserve_host(pipe, producer, roi, &host)) return FALSE;
  if(dt_halide_download(image->pixels, host.pixels->buffer.host))
  {
    dt_halide_free(host.pixels);
    pipe->device_error = TRUE;
    return FALSE;
  }
  dt_halide_free(image->pixels);
  *image = host;
  return TRUE;
}

static dt_iop_colorspace_type_t _picker_space(const dt_iop_colorspace_type_t space)
{
  if(space == IOP_CS_LCH) return IOP_CS_LAB;
  if(space == IOP_CS_HSL || space == IOP_CS_JZCZHZ) return IOP_CS_RGB;
  return space;
}

static gboolean _blend_on_target(const dt_dev_pixelpipe_t *pipe, const dt_pipe_pixels_t *image,
                                 const dt_iop_colorspace_type_t target)
{
  const dt_iop_colorspace_type_t from = image->format.cst;
  return from == target || from == IOP_CS_RAW || target == IOP_CS_RAW
         || (dt_halide_matrix_profile(pipe->work_profile_info) && dt_halide_lab_pair(from, target));
}

static gboolean _finish_operation(dt_dev_pixelpipe_iop_t *piece,
                                  dt_pipe_pixels_t *input, dt_pipe_pixels_t *output,
                                  dt_dev_observations_t *obs, const dt_pipe_stage_t stage)
{
  dt_iop_module_t *const module = piece->module;
  const dt_iop_roi_t *const in = &piece->processed_roi_in;
  const dt_iop_roi_t *const out = &piece->processed_roi_out;
  const dt_iop_colorspace_type_t blend = piece->plan.blend_cst;
  const gboolean picking = piece->plan.picker && !obs->picked;
  const gboolean pick_blend = picking && blend != IOP_CS_NONE && _picker_space(obs->request->cst) == blend;

  if(picking && !pick_blend && !_pick_module(obs, piece, input, output)) return FALSE;
  const gboolean complete = stage == DT_PIPE_RESULT;
  if((complete && blend != IOP_CS_NONE) || pick_blend)
  {
    if(complete && _on_device(output) && (!_blend_on_target(piece->pipe, input, blend)
                                       || !_blend_on_target(piece->pipe, output, blend)))
    {
      if(!dt_dev_pixelpipe_host(piece->pipe, input->pixels) || !_readback(piece->pipe, piece, out, output))
        return FALSE;
    }
    const gboolean gpu = output ? _on_device(output) : !_host_readable(input->pixels);
    if(!_convert(piece, input, in, blend, gpu, FALSE)
       || (output && !_convert(piece, output, out, blend, gpu, complete))) return FALSE;
    if(pick_blend && !_pick_module(obs, piece, input, output)) return FALSE;
  }

  if(!complete || !_piece_wants_blending(piece)) return TRUE;
  if(_on_device(output))
  {
    dt_dev_pixelpipe_t *const pipe = piece->pipe;
    dt_halide_buffer_t *const result = dt_halide_alloc_channels(pipe->halide, out, output->format.channels);
    const dt_halide_call_t images = { pipe->halide, &input->pixels->buffer, &output->pixels->buffer,
                                      .arguments = pipe->nocache ? NULL : &piece->arguments };
    if(!result || dt_develop_blend_halide(piece, &images, result, in, out))
    {
      dt_halide_free(result);
      if(_attempt_live(pipe)) pipe->device_error = TRUE;
      return FALSE;
    }
    dt_halide_free(output->pixels);
    output->pixels = result;
    return TRUE;
  }
  dt_develop_blend_process(module, piece, input->pixels->buffer.host, output->pixels->buffer.host, in, out);
  return !piece->process_failed;
}


static gboolean _run_kernel(dt_dev_pixelpipe_iop_t *piece, const gboolean tiled,
                            dt_pipe_pixels_t *input, dt_pipe_pixels_t *output)
{
  dt_iop_module_t *const module = piece->module;
  dt_dev_pixelpipe_t *const pipe = piece->pipe;
  const dt_iop_roi_t *const in = &piece->processed_roi_in;
  const dt_iop_roi_t *const out = &piece->processed_roi_out;
  const size_t in_bpp = dt_iop_buffer_dsc_to_bpp(&piece->dsc_in);
  const size_t bpp = piece->plan.bpp;
  if(_on_device(output))
  {
    dt_print_pipe(DT_DEBUG_PIPE, "process Halide", pipe, module, in, out,
                  "%s, %s -> device", dt_halide_name(pipe->halide), _on_device(input) ? "device" : "host");
    const dt_halide_call_t call = { pipe->halide, &input->pixels->buffer, &output->pixels->buffer,
                                      .arguments = pipe->nocache ? NULL : &piece->arguments };
    const int err = dt_iop_run_halide(piece, call);
    if(err && _attempt_live(pipe)) pipe->device_error = TRUE;
    return !err;
  }
  void *const src = input->pixels->buffer.host;
  void *const dst = output->pixels->buffer.host;
  const gboolean benchmark = darktable.bench_module && _is_debug_pipe(pipe)
    && dt_str_commasubstring(darktable.bench_module, module->op);
  const gboolean dump = darktable.dump_pfm_pipe && _is_debug_pipe(pipe);
  dt_print_pipe(DT_DEBUG_PIPE, tiled ? "process tiled" : "process", pipe, module, in, out,
                "%s -> %s", dt_iop_colorspace_to_name(input->format.cst),
                dt_iop_colorspace_to_name(output->format.cst));

  if(dump)
    dt_dump_pipe_pfm(module->op, src, in->width, in->height, in_bpp,
                     TRUE, dt_dev_pixelpipe_type_to_str(pipe->type));
  if(tiled)
    module->process_tiling(module, piece, src, dst, in, out, in_bpp);
  else
  {
    if(benchmark) _cpu_benchmark(pipe, module, piece, src, dst, out, in);
    module->process(module, piece, src, dst, in, out);
  }
  if(dump && !piece->process_failed)
  {
    dt_dump_pipe_pfm(module->op, dst, out->width, out->height, bpp,
                     FALSE, dt_dev_pixelpipe_type_to_str(pipe->type));
    _dump_pipe_pfm_diff(module->op, src, in, in_bpp, dst, out, bpp,
                        dt_dev_pixelpipe_type_to_str(pipe->type));
  }
  return !piece->process_failed;
}

static gboolean _observe_pixels(dt_dev_pixelpipe_iop_t *piece, const dt_pipe_pixels_t *image,
                                const gboolean output, dt_dev_observations_t *obs)
{
  if(!obs) return TRUE;
  const dt_preview_query_t *const query = _query(obs, piece->module);
  if(!query || query->output != output) return TRUE;

  assert(image->format.datatype == TYPE_FLOAT);
  GBytes *const answer = query->measure(piece, image->pixels, query->params, query->request);
  if(!answer)
  {
    if(_on_device(image)) piece->pipe->device_error = TRUE;
    return FALSE;
  }
  g_hash_table_replace(obs->answers, (gpointer)query, answer);
  return TRUE;
}

static gboolean _record_readout(dt_dev_pixelpipe_iop_t *piece, const dt_pipe_pixels_t *input,
                                 const dt_pipe_pixels_t *output)
{
  if(!piece->plan.readout || piece->readout || !piece->record_readout) return TRUE;

  // the observation is a consumer of the same unblended values as the mask
  const gboolean pair = piece->readout_source != DT_DEV_READOUT_PREVIEW_INPUT;
  const dt_halide_call_t call = {
    dt_dev_pixelpipe_reader(piece->pipe, pair ? output->pixels : input->pixels),
    &input->pixels->buffer, pair ? &output->pixels->buffer : NULL
  };
  const int err = piece->record_readout(piece, &call);
  if(err && dt_halide_on_device(call.backend)) piece->pipe->device_error = TRUE;
  return !err;
}

static gboolean _evaluate(dt_dev_pixelpipe_iop_t *piece, const gboolean tiled, dt_pipe_pixels_t *input,
                          dt_pipe_pixels_t *output, dt_dev_observations_t *obs, gboolean *collected,
                          const dt_pipe_stage_t stage)
{
  const dt_iop_roi_t *const roi = &piece->processed_roi_in;
  piece->process_failed = FALSE;
  dt_dev_prepare_piece_cfa(piece, roi);
  *collected = FALSE;
  const gboolean gpu = output ? _on_device(output) : !_host_readable(input->pixels);
  return _convert(piece, input, roi, piece->plan.input_cst, gpu, FALSE)
    && _attempt_live(piece->pipe)
    && _collect_histogram(piece, input, collected)
    && _observe_pixels(piece, input, FALSE, obs)
    && _attempt_live(piece->pipe)
    && (!output || (_run_kernel(piece, tiled, input, output)
                    && _attempt_live(piece->pipe)
                    && _observe_pixels(piece, output, TRUE, obs)))
    && _record_readout(piece, input, output)
    && _finish_operation(piece, input, output, obs, stage);
}

static gboolean _requires_readout(const dt_dev_pixelpipe_iop_t *piece)
{
  return piece->plan.readout
    && (piece->readout_source != DT_DEV_READOUT_FULL_IMAGE || dt_pipe_no_mask_display(piece->pipe));
}

static gboolean _dispatch(dt_dev_pixelpipe_iop_t *piece, dt_pipe_pixels_t *input,
                          dt_pipe_pixels_t *output, dt_dev_observations_t *obs,
                          const dt_pipe_stage_t stage)
{
  gboolean collected;
  if(stage == DT_PIPE_INPUT) return _evaluate(piece, FALSE, input, NULL, obs, &collected, stage);
  dt_dev_pixelpipe_t *const pipe = piece->pipe;
  dt_iop_module_t *const module = piece->module;
  // the host presenter can finish a host input directly. Mask display
  // also uses the window profile on both sides of the display kernel
  const gboolean gpu = piece->process_halide && dt_halide_on_device(pipe->halide)
    && !(dt_iop_module_is_gamma(module) && (dt_pipe_mask_display(pipe) || _host_readable(input->pixels)))
    && !_carries_marks(piece, &piece->processed_roi_in, &piece->processed_roi_out);
  const gboolean tiled = !gpu && _needs_tiling(piece);
  dt_times_t start;
  dt_get_perf_times(&start);
  if(gpu)
  {
    if(!_halide_output(pipe, output, &piece->processed_roi_out)) return FALSE;
  }
  else
  {
    if(!dt_dev_pixelpipe_host(pipe, input->pixels)) return FALSE;
    if(stage == DT_PIPE_OPERATION)
    {
      output->pixels = dt_halide_alloc_channels(dt_halide_backend(NULL), &piece->processed_roi_out,
                                                  output->format.channels);
      if(!output->pixels) return FALSE;
    }
    else if(!_reserve_host(pipe, piece, &piece->processed_roi_out, output)) return FALSE;
  }

  if(!_evaluate(piece, tiled, input, output, obs, &collected, stage)) return FALSE;
  if(_requires_readout(piece) && !piece->readout) return FALSE;

  dt_show_times_f(&start, "[dev_pixelpipe]", "[%s] processed `%s%s' on %s%s%s%s",
    dt_dev_pixelpipe_type_to_str(pipe->type), module->op, dt_iop_get_instance_id(module),
    gpu ? dt_halide_name(pipe->halide) : "CPU", tiled ? " with tiling" : "",
    !collected ? "" : gpu ? ", collected histogram on GPU" : ", collected histogram on CPU",
    stage != DT_PIPE_RESULT || !_piece_wants_blending(piece) ? "" : _on_device(output)
      ? ", blended on GPU" : ", blended on CPU");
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
    float *const analyse = dt_dev_pixelpipe_host(pipe, image->pixels);
    const int ch = image->format.channels;
    if(!analyse)
      dt_print_pipe(DT_DEBUG_ALWAYS, "invalid NaN analysis", pipe, module, &roi_in, roi_out);
    else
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
          pipe, module, &roi_in, roi_out,
          "NaNs=%d Infinites=%d ch3=%d min: (%.4f; %.4f; %.4f) max: (%.4f; %.4f; %.4f)",
          hasnan, hasinf, ch3, vmin[0], vmin[1], vmin[2], vmax[0], vmax[1], vmax[2]);
      else
        dt_print_pipe(DT_DEBUG_ALWAYS, hasinf > 0 || hasnan > 0 ? "NaN/INFINITE" : "out range",
          pipe, module, &roi_in, roi_out,
          "NaNs=%d Infinites=%d min: (%.4f) max: (%.4f)",
          hasnan, hasinf, vmin[0], vmax[0]);
    }
  }
}

// proofing modifies its input. Keep the original delivery available for
// another observation, including one requesting native CMYK samples
static GBytes *_frame_pixels(dt_dev_pixelpipe_t *pipe, dt_halide_buffer_t *image, dt_pipe_outputs_t *readout)
{
  const dt_dev_observations_t *const obs = readout->observations;
  const gboolean simulate = dt_color_proof_converts(&pipe->delivery, &pipe->resolved_proof)
    || (!pipe->mask_display && pipe->gamut_warning.enabled);
  if(!readout->piece || !simulate || (pipe->mask_display && !readout->scratch))
  {
    if(readout->piece && obs)
      readout->pixels = pipe->mask_display ? readout->scratch : (const float *)image->buffer.host;
    return dt_halide_publish(image);
  }

  const size_t count = (size_t)readout->roi.width * readout->roi.height;
  float *pixels = readout->scratch;
  if(!pipe->mask_display)
  {
    pixels = dt_alloc_align_float(4 * count);
    if(!pixels) return NULL;
    dt_iop_image_copy(pixels, (const float *)image->buffer.host, 4 * count);
  }
  if(!_proof_output(pipe, pixels, readout))
  {
    if(!pipe->mask_display) dt_free_align(pixels);
    return NULL;
  }
  return pipe->mask_display ? dt_halide_publish(image)
                            : g_bytes_new_with_free_func(pixels, 4 * count * sizeof(float), dt_free_align_ptr, pixels);
}

static gboolean _execute_step(dt_dev_pixelpipe_iop_t *piece, dt_pipe_pixels_t *image,
                              dt_pipe_outputs_t *readout, const dt_pipe_stage_t stage)
{
  dt_dev_pixelpipe_t *const pipe = piece->pipe;
  const dt_iop_module_t *const module = piece->module;
  const dt_iop_roi_t *const roi_in = &piece->processed_roi_in;
  const dt_iop_roi_t *const roi_out = &piece->processed_roi_out;

  if(piece->plan.crop_input)
  {
    const dt_halide_backend_t *const backend = dt_dev_pixelpipe_reader(pipe, image->pixels);
    dt_halide_buffer_t *const window = dt_halide_float_window(backend, image->pixels, roi_in);
    if(!window)
    {
      if(dt_halide_on_device(backend)) pipe->device_error = TRUE;
      return FALSE;
    }
    dt_halide_free(image->pixels);
    image->pixels = window;
  }

  // sampling the complete native grid is the identity
  if(piece->region == DT_DEV_REGION_SCALE && piece->plan.next
     && !memcmp(roi_in, roi_out, sizeof(*roi_in)))
    return TRUE;

  // a mask view only needs geometry and delivery after its producer
  if(dt_pipe_is_full(pipe) && dt_pipe_mask_display(pipe)
     && !(module->operation_tags() & IOP_TAG_DISTORT) && !dt_iop_module_is_gamma(module)
     && dt_iop_buffer_dsc_to_bpp(&image->format) == piece->plan.bpp
     && !memcmp(roi_in, roi_out, sizeof(*roi_in)))
    return TRUE;

  if(stage == DT_PIPE_RESULT && piece->raster_bytes) _discard_rasters(piece);
  dt_pipe_pixels_t input = *image;
  *image = (dt_pipe_pixels_t){ .format = piece->plan.format };
  piece->arguments.used = 0;
  const gboolean marks = stage == DT_PIPE_RESULT && _carries_marks(piece, roi_in, roi_out);
  const gboolean masked = readout->observations && pipe->mask_display && dt_iop_module_is_gamma(module);
  dt_halide_buffer_t *const original = marks || masked ? dt_halide_ref(input.pixels) : NULL;
  gboolean success = _dispatch(piece, &input, image, readout->observations, stage);
  dt_halide_free(input.pixels);
  if(success && marks)
  {
    const float *const in = (const float *)original->buffer.host;
    float *const out = (float *)image->pixels->buffer.host;
    const int dx = roi_out->x - roi_in->x, dy = roi_out->y - roi_in->y;
    DT_OMP_FOR()
    for(int y = 0; y < roi_out->height; y++)
    {
      const float *const src = in + 4 * ((size_t)(y + dy) * roi_in->width + dx);
      float *const dst = out + 4 * (size_t)y * roi_out->width;
      for(int x = 0; x < roi_out->width; x++) dst[4*x+3] = src[4*x+3];
    }
  }
  else if(success && original)
  {
    const size_t n = (size_t)roi_in->width * roi_in->height;
    const float *const clean = (const float *)original->buffer.host;
    readout->scratch = dt_alloc_align_float(4 * n);
    if(!readout->scratch) success = FALSE;
    else if(pipe->output_clip) dt_dev_pixelpipe_clip_output(readout->scratch, clean, n);
    else dt_iop_image_copy(readout->scratch, clean, 4 * n);
  }
  dt_halide_free(original);
  if(!success || stage != DT_PIPE_RESULT) return success;
  if(piece->arguments.values)
    g_ptr_array_set_size(piece->arguments.values, piece->arguments.used);

  _store_pixels(pipe, piece, _image_key(piece), _planned_bytes(piece), image);

  if(g_hash_table_size(piece->raster_masks))
  {
    piece->raster_hash = pipe->nocache ? DT_INVALID_HASH : dt_dev_pixelpipe_piece_hash(piece, roi_out, TRUE);
    piece->raster_bytes = sizeof(float) * roi_out->width * roi_out->height
                          * g_hash_table_size(piece->raster_masks);
    pipe->mask_cache_size += piece->raster_bytes;
  }

  // a missing plane gives zero coverage for this render. A later retry
  // can supply it without changing the image key, so keep the suffix private
  if(_missing_raster(piece)) pipe->missing_input = pipe->nocache = TRUE;

  if(darktable.unmuted & DT_DEBUG_NAN) _report_range(piece, image);
  return TRUE;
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

static gboolean _prepare_layers(dt_dev_pixelpipe_iop_t *last, GSList **layers);

static gboolean _execute_range(dt_dev_pixelpipe_t *pipe, dt_pipe_range_t range,
                                const dt_iop_roi_t *roi, dt_pipe_outputs_t *readout, dt_pipe_pixels_t *image)
{
  for(dt_dev_pixelpipe_iop_t *p = range.first ? range.first->plan.previous : range.last; p; p = p->plan.previous)
  {
    if(_load_pixels(pipe, _image_key(p), _planned_bytes(p), image)) break;
    range.first = p;
  }

  if(!image->pixels)
  {
    const gboolean device = range.first && range.first->process_halide && dt_halide_on_device(pipe->halide)
                            && (range.first != range.last || range.stage != DT_PIPE_INPUT);
    if(!_read_source(pipe, range.first ? &range.first->processed_roi_in : roi, device, image)) return FALSE;
  }
  readout->first = range.first;
  for(dt_dev_pixelpipe_iop_t *p = range.first; p; p = p->plan.next)
  {
    if(!_attempt_live(pipe)) return FALSE;
    const dt_pipe_stage_t stage = p == range.last ? range.stage : DT_PIPE_RESULT;
    if(!_execute_step(p, image, readout, stage)) return FALSE;
    if(pipe->nocache)
    {
      if(!p->plan.previous) _release_source(&pipe->cache);
      if(p == pipe->detail_sink) dt_dev_clear_scharr_mask(pipe);
      // layered export and preview hover read the original planes after processing
      if(pipe->mask_cache_size && !pipe->store_all_raster_masks && !dt_pipe_is_preview(pipe))
        for(dt_dev_pixelpipe_iop_t *src = p->plan.previous; src; src = src->plan.previous)
          if(src->plan.raster_sink == p) _discard_rasters(src);
    }
    if(p == range.last) break;
  }
  return TRUE;
}

static gboolean _execute(dt_dev_pixelpipe_t *pipe, const dt_develop_t *dev,
                         dt_dev_pixelpipe_iop_t *last, const dt_iop_roi_t *roi,
                         dt_pipe_outputs_t *readout, dt_pipe_pixels_t *image)
{
  if(!_attempt_live(pipe) || dev->gui_leaving) return FALSE;
  dt_pipe_range_t range = _required_range(pipe, readout->observations);
  if(range.first && range.stage != DT_PIPE_RESULT && _load_pixels(pipe, _image_key(last), _planned_bytes(last), image))
  {
    dt_pipe_pixels_t observed = { 0 };
    const gboolean ok = _execute_range(pipe, range, roi, readout, &observed);
    dt_halide_free(observed.pixels);
    if(!ok) return FALSE;
    // a host prefix may have rotated through the delivery's former slot
    if(_find(pipe, _image_key(last), _planned_bytes(last)) < 0)
      _stage(pipe, last, _image_key(last), _planned_bytes(last), &image->format, dt_halide_ref(image->pixels));
  }
  else
  {
    range.last = last;
    range.stage = DT_PIPE_RESULT;
    if(!_execute_range(pipe, range, roi, readout, image)) return FALSE;
  }
  if(last && dt_iop_module_is_gamma(last->module))
  {
    readout->piece = last;
    readout->roi = last->processed_roi_in;
  }
  return _attempt_live(pipe) && (pipe->nested || _readback(pipe, last, roi, image))
    && (!pipe->store_all_raster_masks || _prepare_layers(last, &readout->layers));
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
    // filtering out the conversion leaves the edit's tone mapping intact
    pipe->output_clip = FALSE;
    memset(encoding, 0, sizeof(*encoding));
    encoding->type = work->type;
    g_strlcpy(encoding->filename, work->filename, sizeof(encoding->filename));
    encoding->profile = work->profile;
    encoding->intent = work->intent;
    encoding->headroom = pipe->image_headroom;
  }
  else
  {
    memset(encoding, 0, sizeof(*encoding));
    encoding->type = DT_COLORSPACE_NONE;
  }
  pipe->view_encoding = *encoding;
  if(!colorout)
  {
    pipe->delivery = (dt_color_delivery_t){ .target = DT_COLOR_TARGET_NONE };
    pipe->resolved_proof = (dt_color_proof_t){ 0 };
  }
  else if(dt_pipe_is_screen(pipe) && dt_color_proof_converts(&pipe->delivery, &pipe->resolved_proof))
    pipe->view_encoding = (dt_color_encoding_t){
      .type = DT_COLORSPACE_LIN_REC2020, .intent = DT_INTENT_RELATIVE_COLORIMETRIC,
      .profile = dt_colorspaces_get_profile(DT_COLORSPACE_LIN_REC2020, "", DT_PROFILE_DIRECTION_OUT)->profile,
      .headroom = pipe->resolved_proof.medium ? 1.0f
        : pipe->resolved_proof.profile ? pipe->resolved_proof.headroom : pipe->image_headroom };
}

static dt_frame_t *_make_frame(dt_dev_pixelpipe_t *pipe,
                               dt_halide_buffer_t *image,
                               const dt_iop_roi_t *roi,
                               const dt_dev_zoom_pos_t pts,
                               dt_pipe_outputs_t *readout)
{
  dt_frame_geometry_t geometry = { .width = roi->width, .height = roi->height, .scale = roi->scale };
  for(int i = 0; i < 6; i++) geometry.zoom_pos[i] = pts[i] * pipe->iscale;
  const dt_frame_output_t output = { .headroom = pipe->image_headroom,
                                     .device = pipe->resolved_proof.profile,
                                     .device_headroom = pipe->resolved_proof.headroom };
  const dt_color_encoding_t *const encoding =
    pipe->mask_display ? &pipe->output_encoding : &pipe->view_encoding;
  GBytes *const pixels = _frame_pixels(pipe, image, readout);
  if(!pixels) return NULL;
  dt_frame_t *const previous = dt_dev_pixelpipe_frame(pipe);
  dt_frame_t *const frame = dt_frame_take(pixels, &geometry, encoding, pipe->output.serial, &output, previous);
  dt_frame_unref(previous);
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
                                const dt_pipe_pixels_t *image,
                                dt_pipe_outputs_t *readout)
{
  const gboolean screen = dt_pipe_is_screen(pipe);
  dt_frame_t *frame = NULL;
  if(screen)
  {
    if(dt_pipe_status(pipe) != DT_DEV_PIXELPIPE_RUNNING || dev->gui_leaving) return FALSE;
    frame = _make_frame(pipe, image->pixels, roi, pts, readout);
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
            : (dt_dev_readout_t){ .module = p->module, .value = p->plan.info,
                                  .iop_order = p->iop_order, .roi = p->processed_roi_in };
          result->frame_width = roi->width;
          result->frame_height = roi->height;
          result->value = g_bytes_ref(result->value);
          readout->observations->results = g_slist_prepend(readout->observations->results, result);
        }
        if(p->plan.preview_histogram && p->histogram_hash != DT_INVALID_HASH)
          _save_histogram(readout->observations, p);
      }
      if(readout->pixels) _measure_preview(dev, pipe, &image->format, readout);
    }
  }

  dt_pthread_mutex_lock(&pipe->backbuf_mutex);
  const gboolean accepted = _attempt_live(pipe) && (!screen || dt_pipe_accept(pipe));
  if(accepted)
  {
    GSList *const previous = pipe->layers;
    pipe->layers = readout->layers;
    readout->layers = previous;
    pipe->backbuf_hash = hash;
    pipe->backbuf_dsc = image->format;
    pipe->backbuf_width = roi->width;
    pipe->backbuf_height = roi->height;
    if(screen)
    {
      dt_frame_t *old = pipe->frame;
      pipe->frame = frame;
      frame = old;
      pipe->output_imgid = pipe->image.id;
      if(!pipe->view.interactive) pipe->settled = *roi;
      dt_dev_observations_t *const pending = pipe->observations;
      pipe->observations = readout->observations;
      readout->observations = pending;
    }
    else
      pipe->backbuf = image->pixels->buffer.host;
  }
  dt_pthread_mutex_unlock(&pipe->backbuf_mutex);
  dt_frame_unref(frame);

  return accepted;
}

static gboolean _attempt(dt_dev_pixelpipe_t *pipe, dt_develop_t *dev,
                         const dt_iop_roi_t *roi, const dt_dev_zoom_pos_t pts,
                         dt_dev_pixelpipe_iop_t *last, dt_dev_measurements_t *measurements)
{
  pipe->mask_display = DT_DEV_PIXELPIPE_DISPLAY_NONE;
  pipe->mask_display_empty = FALSE;
  pipe->bypass_blendif = FALSE;
  pipe->device_error = FALSE;

  dt_pipe_pixels_t image = { 0 };
  dt_pipe_outputs_t readout = { .observations = _begin_observations(measurements) };
  const dt_hash_t key = _region_hash(pipe, last ? last->plan.output : pipe->source_key, roi);
  dt_dev_nested_image_t *const nested = pipe->nested;
  if(pipe->missing_input) pipe->nocache = TRUE;
  const gboolean reuse = nested && !pipe->missing_input && key != DT_INVALID_HASH && nested->key == key;
  const gboolean success = reuse || _execute(pipe, dev, last, roi, &readout, &image);
  const gboolean complete = success && !pipe->device_error && _attempt_live(pipe)
    && (nested ? dt_pipe_accept(pipe) : _publish_output(pipe, dev, roi, pts, key, &image, &readout));
  if(complete && nested && !reuse)
  {
    dt_halide_free(nested->pixels);
    nested->pixels = g_steal_pointer(&image.pixels);
    nested->key = pipe->missing_input ? DT_INVALID_HASH : key;
  }
  dt_halide_free(image.pixels);
  _finish_auxiliary(pipe, readout.first, complete);
  dt_dev_pixelpipe_cache_finish(pipe, complete);
  _discard_observations(readout.observations);
  dt_free_align(readout.seen);
  g_slist_free_full(readout.layers, _free_layer);
  dt_free_align(readout.inks);
  dt_free_align(readout.scratch);
  return complete;
}

gboolean dt_dev_pixelpipe_render(dt_dev_pixelpipe_t *pipe, dt_develop_t *dev,
                                 const dt_dev_render_request_t *request)
{
  if(dt_atomic_get_int(&pipe->shutdown) != DT_DEV_PIXELPIPE_STOP_NODES)
    dt_atomic_set_int(&pipe->shutdown, DT_DEV_PIXELPIPE_PROCESSING);
  pipe->runs++;
  // a CPU retry belongs to the failed request. Keep its target in the
  // completed frame's identity until the next render starts
  pipe->halide = pipe->nested ? pipe->nested->target : darktable.compute_backend;
  const gboolean device_work = dt_halide_render_begin(pipe->halide, dt_pipe_is_export(pipe));

  const dt_iop_roi_t *const roi = &request->roi;
  pipe->final_width = roi->width;
  pipe->final_height = roi->height;
  const float zx = (roi->x + 0.5f * roi->width) / roi->scale;
  const float zy = (roi->y + 0.5f * roi->height) / roi->scale;
  dt_dev_zoom_pos_t pts = { zx, zy, zx + 1000.f, zy, zx, zy + 1000.f };

  dt_pthread_mutex_lock(&pipe->busy_mutex);
  pipe->scale_filter = dt_interpolation_new(DT_INTERPOLATION_USERPREF);
  pipe->warp_filter = dt_interpolation_new(DT_INTERPOLATION_USERPREF_WARP);
  dt_dev_pixelpipe_transform(pipe, TRUE, 0, DT_DEV_TRANSFORM_DIR_ALL_GEOMETRY, pts, 3);
  _resolve_output_encoding(pipe, dev);
  if(pipe->view.fast)
    pipe->type |= DT_DEV_PIXELPIPE_FAST;
  else
    pipe->type &= ~DT_DEV_PIXELPIPE_FAST;

  dt_dev_measurements_t *const measurements = dev->gui_attached && dt_pipe_is_basic(pipe)
    ? _get_measurements(pipe) : NULL;
  dt_dev_measurements_t *const preview = dt_pipe_is_preview(pipe) ? measurements : NULL;
  dt_dev_pixelpipe_cache_begin(pipe);
  dt_dev_pixelpipe_iop_t *const last =
    _plan_request(pipe, dev, request, preview ? preview->module : NULL, measurements ? measurements->readouts : NULL);
  dt_print_pipe(DT_DEBUG_PIPE, "pipe starting", pipe, NULL, NULL, roi, "'%s' ID=%i",
                pipe->image.filename, pipe->image.id);
  dt_print_mem_usage("before pixelpipe process");

  gboolean complete = _attempt(pipe, dev, roi, pts, last, preview);
  if(pipe->device_error && _attempt_live(pipe))
  {
    dt_print(DT_DEBUG_ALWAYS, "[halide] %s failed, retrying on CPU", dt_halide_name(pipe->halide));
    pipe->halide = dt_halide_backend(NULL);
    dt_dev_pixelpipe_cache_flush(pipe);
    dt_dev_pixelpipe_cache_begin(pipe);
    complete = _attempt(pipe, dev, roi, pts, last, preview);
  }
  _release_measurements(measurements);
  dt_pthread_mutex_unlock(&pipe->busy_mutex);
  if(device_work) dt_halide_render_end(dt_pipe_is_export(pipe));

  if(!complete) return TRUE;
  dt_dev_pixelpipe_cache_report(pipe);
  dt_print_pipe(DT_DEBUG_PIPE, "pipe finished", pipe, NULL, roi, NULL,
                "'%s' ID=%i", pipe->image.filename, pipe->image.id);
  dt_print_mem_usage("after pixelpipe process");
  return FALSE;
}

gboolean dt_dev_pixelpipe_process(dt_dev_pixelpipe_t *pipe, dt_develop_t *dev,
                                  const int x, const int y, const int width, const int height,
                                  const float scale)
{
  const dt_dev_render_request_t request = { .roi = { x, y, width, height, scale } };
  return dt_dev_pixelpipe_render(pipe, dev, &request);
}

gboolean dt_dev_pixelpipe_process_no_gamma(dt_dev_pixelpipe_t *pipe, dt_develop_t *dev,
                                           const int x, const int y, const int width, const int height,
                                           const float scale)
{
  const dt_dev_render_request_t request = { .roi = { x, y, width, height, scale }, .omit_gamma = TRUE };
  return dt_dev_pixelpipe_render(pipe, dev, &request);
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
  // rotatepixels needs the warp support to determine the size of the canvas
  pipe->warp_filter = dt_interpolation_new(DT_INTERPOLATION_USERPREF_WARP);
  dt_iop_roi_t roi_in = (dt_iop_roi_t){ 0, 0, width_in, height_in, 1.0f };
  dt_iop_roi_t native = { 0, 0, pipe->image.width, pipe->image.height, 1.f };
  dt_print_pipe(DT_DEBUG_PIPE,
                "get dimensions",
                pipe, NULL, &roi_in, NULL, "ID=%i", pipe->image.id);
  dt_iop_roi_t roi_out = roi_in;
  for(GList *n = pipe->nodes; n; n = n->next)
  {
    dt_dev_pixelpipe_iop_t *const piece = n->data;
    dt_iop_module_t *const module = piece->module;

    piece->buf_in = roi_in;
    piece->native_in = pipe->iscale > 1.f ? native : roi_in;

    // skip this module?
    if(dt_dev_pixelpipe_piece_active(piece))
    {
      // a preview must place points on the full image without consulting
      // another pipe. Bind the actual grid last for stateful geometry callbacks
      if(pipe->iscale > 1.f && dt_iop_module_modifies_roi_out(module))
      {
        dt_dev_pixelpipe_iop_t full = *piece;
        full.iscale = 1.f;
        full.buf_in = native;
        module->modify_roi_out(module, &full, &native, &full.buf_in);
      }
      module->modify_roi_out(module, piece, &roi_out, &roi_in);
      if((darktable.unmuted & DT_DEBUG_PIPE)
          && dt_iop_module_modifies_roi_out(module))
      {
        const gboolean modified = memcmp(&roi_out, &roi_in, sizeof(dt_iop_roi_t));
        dt_print_pipe(DT_DEBUG_PIPE,
                      modified ? "modified roi OUT" : "identical roi OUT",
                      pipe, module, &roi_in, &roi_out);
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

// a mask follows the image grids. An identity forwards its reference and
// each actual transform releases the preceding temporary
static dt_halide_buffer_t *_transform_mask(dt_dev_pixelpipe_iop_t *first,
                                           dt_dev_pixelpipe_iop_t *last,
                                           dt_halide_buffer_t *source)
{
  const dt_halide_backend_t *const backend = last->blend_images ? last->blend_images->backend
                                                               : last->pipe->halide;
  dt_halide_buffer_t *mask = dt_halide_ref(source);
  if(!dt_halide_on_device(backend) && !dt_dev_pixelpipe_host(last->pipe, mask)) goto error;
  for(dt_dev_pixelpipe_iop_t *p = first; p != last->plan.next; p = p->plan.next)
  {
    // a mask can sample the consumer's window directly even when the image is retained at full extent
    const dt_iop_roi_t *const roi = p->plan.next ? &p->plan.next->processed_roi_in : &p->processed_roi_out;
    if(!p->plan.distort_mask)
    {
      if(!memcmp(&p->processed_roi_in, roi, sizeof(*roi))) continue;
      dt_print_pipe(DT_DEBUG_ALWAYS, "distort mask request", p->pipe, p->module,
                    &p->processed_roi_in, roi, "missing mask transform");
      goto error;
    }
    dt_halide_buffer_t *const next = dt_halide_alloc_channels(backend, roi, 1);
    if(!next) goto error;
    const dt_halide_call_t call = { backend, &mask->buffer, &next->buffer };
    const int err = p->plan.distort_mask(p, &call);
    dt_halide_free(mask);
    mask = next;
    if(err) goto error;
  }
  return mask;

error:
  if(dt_halide_on_device(backend)) last->pipe->device_error = TRUE;
  last->process_failed = TRUE;
  dt_halide_free(mask);
  return NULL;
}

dt_halide_buffer_t *dt_dev_get_raster_mask(const dt_dev_pixelpipe_iop_t *source, const dt_mask_id_t id,
                                           dt_dev_pixelpipe_iop_t *target)
{
  if(!source || !dt_dev_pixelpipe_writes_raster(source)) return NULL;
  dt_halide_buffer_t *const mask = g_hash_table_lookup(source->raster_masks, GINT_TO_POINTER(id));
  return mask ? _transform_mask(source->plan.next, target, mask) : NULL;
}

// finish device work before handing the image to a file writer. A layer
// transform or readback failure can still retry the complete plan on CPU
static gboolean _prepare_layers(dt_dev_pixelpipe_iop_t *last, GSList **layers)
{
  for(dt_dev_pixelpipe_iop_t *p = last; p; p = p->plan.previous)
  {
    GHashTableIter iter;
    gpointer key, value;
    g_hash_table_iter_init(&iter, p->raster_masks);
    while(g_hash_table_iter_next(&iter, &key, &value))
    {
      if(!_attempt_live(p->pipe)) return FALSE;
      dt_halide_buffer_t *const mask = _transform_mask(p->plan.next, last, value);
      if(!mask) return FALSE;
      if(!dt_dev_pixelpipe_host(p->pipe, mask))
      {
        dt_halide_free(mask);
        return FALSE;
      }
      const char *const name = g_hash_table_lookup(p->module->raster_mask_names, key);
      dt_dev_layer_t *const layer = g_new(dt_dev_layer_t, 1);
      layer->name = g_strdup(name ? name : p->module->name());
      layer->pixels = g_steal_pointer(&mask->storage);
      dt_halide_free(mask);
      *layers = g_slist_prepend(*layers, layer);
    }
    _discard_rasters(p);
  }
  return TRUE;
}

void dt_dev_clear_scharr_mask(dt_dev_pixelpipe_t *pipe)
{
  dt_halide_free(pipe->scharr.data);
  pipe->scharr = (dt_dev_detail_mask_t){ 0 };
}

dt_halide_buffer_t *dt_dev_distort_detail_mask(dt_dev_pixelpipe_iop_t *piece, dt_halide_buffer_t *src)
{
  dt_dev_pixelpipe_iop_t *const producer = piece->pipe->detail_source;
  if(!producer || piece->iop_order < producer->iop_order) return NULL;
  // demosaic produces detail before resampling, rawprepare after cropping
  dt_dev_pixelpipe_iop_t *const first =
    producer->detail_roi == &producer->processed_roi_in ? producer : producer->plan.next;
  return _transform_mask(first, piece, src);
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
