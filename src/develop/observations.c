/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "develop/observations.h"
#include "common/color_picker.h"
#include "common/histogram.h"
#include "common/iop_profile.h"
#include "control/control.h"
#include "control/signal.h"
#include "develop/develop.h"
#include "develop/format.h"
#include "develop/preview_data.h"
#include "gui/color_picker_proxy.h"
#include "gui/gtk.h"
#include "halide/kernels.h"
#include "libs/colorpicker.h"
#include "libs/lib.h"

#include <assert.h>

dt_hash_t dt_dev_piece_histogram_key(dt_dev_pixelpipe_iop_t *piece)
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

gboolean dt_dev_piece_collect_histogram(dt_dev_pixelpipe_iop_t *piece, const dt_pipe_pixels_t *image,
                                   gboolean *collected)
{
  if(!piece->plan.preview_histogram) return TRUE;
  const dt_hash_t key = dt_dev_piece_histogram_key(piece);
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

void dt_dev_measurements_release(dt_dev_measurements_t *request)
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
  dt_dev_measurements_release(previous);
}

dt_dev_measurements_t *dt_dev_measurements_get(dt_dev_pixelpipe_t *pipe)
{
  dt_pthread_mutex_lock(&pipe->backbuf_mutex);
  dt_dev_measurements_t *const request = pipe->measurements;
  if(request) dt_atomic_incr_int(&request->refs);
  dt_pthread_mutex_unlock(&pipe->backbuf_mutex);
  return request;
}

dt_dev_observations_t *dt_dev_observations_new(dt_dev_measurements_t *request)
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

void dt_dev_observations_free(dt_dev_observations_t *obs)
{
  if(!obs) return;
  dt_dev_measurements_release(obs->request);
  dt_free_align(obs->colors);
  dt_scope_result_clear(&obs->scope);
  g_slist_free_full(obs->histograms, _free_histogram);
  g_slist_free_full(obs->results, dt_dev_readout_free);
  g_clear_pointer(&obs->answers, g_hash_table_destroy);
  dt_free_align(obs);
}

// a piece keeps its working histogram (automatic levels reads it). The
// module's copy is read by GTK and must stay intact until a frame commits
void dt_dev_observations_save_histogram(dt_dev_observations_t *obs, const dt_dev_pixelpipe_iop_t *piece)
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

const dt_preview_query_t *dt_dev_observations_query(const dt_dev_observations_t *obs, const dt_iop_module_t *module)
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
  dt_dev_observations_free(obs);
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

gboolean dt_dev_observations_pick(dt_dev_observations_t *obs, const dt_dev_pixelpipe_iop_t *piece,
                             const dt_pipe_pixels_t *input, const dt_pipe_pixels_t *output)
{
  obs->picked = _pick(obs, piece, input, &piece->processed_roi_in, PIXELPIPE_PICKER_INPUT, obs->input)
    && (!obs->request->samples->pick_output
        || _pick(obs, piece, output, &piece->processed_roi_out, PIXELPIPE_PICKER_OUTPUT, obs->output));
  return obs->picked;
}

void dt_dev_observations_measure_preview(dt_dev_observations_t *obs, dt_develop_t *dev,
                                         const dt_dev_pixelpipe_iop_t *piece, const dt_iop_buffer_dsc_t *dsc,
                                         const dt_iop_roi_t *roi, const float *pixels, const float *inks)
{
  dt_dev_pixelpipe_t *const pipe = piece->pipe;
  const dt_dev_measurements_t *const request = obs->request;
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
    if(dt_color_picker_box(piece, roi, sample, PIXELPIPE_PICKER_INPUT, box)) continue;
    if(i == 0 && request->restricted)
    {
      area.crop_x = box[0];
      area.crop_y = box[1];
      area.crop_right = roi->width - box[2];
      area.crop_bottom = roi->height - box[3];
    }

    dt_picker_result_t *const result = &obs->colors[i];
    if(!dt_color_picker_rgb_stats(dsc, pixels, roi, box, sample->denoise, result,
                                  profile, scope)) continue;
    result->device_channels = inks
      && dt_color_picker_values(dsc, inks, roi, box, sample->denoise, result->device)
      ? dt_color_proof_channels(&pipe->delivery, &pipe->resolved_proof) : 0;
    if(profile && gtk_profile && gtk_profile != profile)
      dt_ioppr_transform_image_colorspace_rgb(result->display[0], result->display[0], DT_PICK_N, 1,
                                              profile, gtk_profile, "picker swatch");
  }
  obs->scope.peak = pipe->delivery.target.peak;
  request->scope.measure(&request->scope, &obs->scope, pixels, &area, profile, scope);
  obs->scope.imgid = pipe->image.id;
}

gboolean dt_dev_observations_measure(dt_dev_pixelpipe_iop_t *piece, const dt_pipe_pixels_t *image,
                                const gboolean output, dt_dev_observations_t *obs)
{
  if(!obs) return TRUE;
  const dt_preview_query_t *const query = dt_dev_observations_query(obs, piece->module);
  if(!query || query->output != output) return TRUE;

  assert(image->format.datatype == TYPE_FLOAT);
  GBytes *const answer = query->measure(piece, image->pixels, query->params, query->request);
  if(!answer)
  {
    if(image->pixels->buffer.device) piece->pipe->device_error = TRUE;
    return FALSE;
  }
  g_hash_table_replace(obs->answers, (gpointer)query, answer);
  return TRUE;
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
