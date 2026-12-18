/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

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

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <cmocka.h>

#include "catalog_fixture.h"
#include "common/iop_profile.h"
#include "develop/blend.h"
#include "develop/frame.h"
#include "develop/pixelpipe.h"
#include "develop/preview_data.h"
#include "gui/color_picker_proxy.h"
#include "halide/kernels.h"
#include "libs/colorpicker.h"
#include "libs/lib.h"
#include "libs/scopes.h"

#ifdef _WIN32
#include "win/main_wrapper.h"
#endif

static dt_develop_t dev;
static dt_iop_module_t *exposure;
static dt_develop_t *saved_dev;
static dt_lib_t *saved_lib;
static dt_lib_t lib;
static dt_colorpicker_sample_t sample = { .point = { .5f, .5f }, .pick_output = TRUE };
static dt_iop_color_picker_t picker;
static float pixels[8 * 8 * 4] DT_ALIGNED_ARRAY;
static gboolean interrupt, interrupt_scope, fail_device;
static dt_colorpicker_sample_t live = { .id = 1, .point = { .5f, .5f } };
static dt_colorpicker_sample_t replacement = { .id = 2, .point = { .5f, .5f } };
static dt_histogram_roi_t measured;
static int publications, runs;
static int received;
static dt_preview_data_t pd;

static void _measure(const dt_scope_request_t *request, dt_scope_result_t *result,
                     const float *input, const dt_histogram_roi_t *roi,
                     const dt_iop_order_iccprofile_info_t *from,
                     const dt_iop_order_iccprofile_info_t *to)
{
  measured = *roi;
  if(interrupt_scope) dt_dev_invalidate_preview(&dev);
}

static void _capture(dt_lib_module_t *self, dt_scope_request_t *request)
{
  request->measure = _measure;
}

static gboolean _publish(dt_lib_module_t *self, dt_scope_result_t *result)
{
  assert_int_equal(result->imgid, dev.image_storage.id);
  publications++;
  return TRUE;
}

static int _process(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  runs++;
  if(fail_device && dt_halide_on_device(call->backend)) return halide_error_code_device_run_failed;
  const int err = piece->module->process_halide(piece, call);
  if(interrupt) dt_dev_invalidate_preview(piece->module->dev);
  if(lib.proxy.colorpicker.live_samples)
    lib.proxy.colorpicker.live_samples->data = &replacement;
  return err;
}

static int _setup(void **state)
{
  saved_dev = darktable.develop;
  saved_lib = darktable.lib;
  dt_dev_init(&dev, TRUE);
  dev.gui_attached = FALSE;
  exposure = calloc(1, sizeof(*exposure));
  assert_false(dt_iop_load_module_by_so(exposure, dt_iop_get_module_so("exposure"), &dev));
  exposure->enabled = TRUE;
  exposure->expanded = TRUE;
  exposure->readout_pipe = DT_DEV_PIXELPIPE_PREVIEW;
  dev.iop = g_list_append(NULL, exposure);
  dt_iop_module_t *const display = calloc(1, sizeof(*display));
  assert_false(dt_iop_load_module_by_so(display, dt_iop_get_module_so("gamma"), &dev));
  display->enabled = TRUE;
  dev.iop = g_list_append(dev.iop, display);
  lib.proxy.histogram.capture = _capture;
  lib.proxy.histogram.publish = _publish;
  dev.image_storage.id = dt_test_catalog_image("mire1.cr2");
  dev.image_storage.buf_dsc = (dt_iop_buffer_dsc_t){
    .channels = 4, .datatype = TYPE_FLOAT, .cst = IOP_CS_RGB
  };
  darktable.develop = &dev;
  darktable.lib = &lib;
  dev.gui_attached = TRUE;
  dt_dev_pixelpipe_t *const pipe = dev.preview_pipe;
  dt_dev_pixelpipe_set_input(pipe, &dev, pixels, 8, 8, 1.f);
  dt_test_catalog_create_nodes(pipe, &dev);
  dt_dev_pixelpipe_get_dimensions(pipe, &dev, 8, 8, &pipe->processed_width, &pipe->processed_height);
  dt_ioppr_set_pipe_work_profile_info(&dev, pipe, DT_COLORSPACE_LIN_REC2020, "", INTENT_RELATIVE_COLORIMETRIC);
  pipe->output.device.type = DT_COLORSPACE_LIN_REC2020;
  pipe->output.device.profile = pipe->work_profile_info->profile;
  dt_dev_pixelpipe_iop_t *const piece = pipe->nodes->data;
  exposure->commit_params(exposure, exposure->default_params, pipe, piece);
  piece->process_halide = _process;
  piece->histogram_bins = 256;
  *state = pipe;
  return 0;
}

static int _teardown(void **state)
{
  if(pd.module) dt_preview_data_free(&pd);
  darktable.lib = saved_lib;
  darktable.develop = saved_dev;
  dt_dev_cleanup(&dev);
  return 0;
}

static void _render(dt_dev_pixelpipe_t *pipe, const gboolean cancel)
{
  interrupt = cancel;
  dt_dev_pixelpipe_capture_observations(&dev, pipe);
  g_atomic_int_set(&pipe->status, DT_DEV_PIXELPIPE_RUNNING);
  const gboolean stopped = dt_dev_pixelpipe_process(pipe, &dev, 0, 0, 8, 8, 1.f);
  dt_atomic_set_int(&pipe->shutdown, DT_DEV_PIXELPIPE_STOP_NO);
  const gboolean superseded = cancel || interrupt_scope;
  assert_int_equal(stopped, superseded);
  assert_ptr_equal(pipe->halide, fail_device ? dt_halide_backend(NULL) : darktable.compute_backend);
  assert_int_equal(dt_pipe_status(pipe), superseded ? DT_DEV_PIXELPIPE_DIRTY : DT_DEV_PIXELPIPE_VALID);
}

static void _attempt(dt_dev_pixelpipe_t *pipe, const float value, const gboolean cancel)
{
  // these tests replace the entire source under the same catalog id
  dt_dev_pixelpipe_cache_flush(pipe);
  for(size_t i = 0; i < G_N_ELEMENTS(pixels); i++) pixels[i] = value;
  _render(pipe, cancel);
}

static int _unexpected_display(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  fail_msg("a superseded request reached the display kernel");
  return -1;
}

static void _superseded(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  _attempt(pipe, .25f, FALSE);
  assert_non_null(pipe->frame);
  const uint32_t frame = dt_frame_id(pipe->frame);
  assert_null(exposure->histogram);
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_non_null(exposure->histogram);
  assert_int_equal(exposure->histogram_stats.pixels, 64);
  uint32_t bins[4 * 256];
  memcpy(bins, exposure->histogram, sizeof(bins));

  dt_dev_pixelpipe_iop_t *const gamma = g_list_last(pipe->nodes)->data;
  gamma->process_halide = _unexpected_display;
  _attempt(pipe, .75f, TRUE);
  gamma->process_halide = gamma->module->process_halide;
  assert_int_equal(dt_frame_id(pipe->frame), frame);
  assert_false(pipe->plan_complete);
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_memory_equal(bins, exposure->histogram, sizeof(bins));
  const int before = publications;
  interrupt_scope = TRUE;
  _attempt(pipe, .75f, FALSE);
  interrupt_scope = FALSE;
  assert_int_equal(dt_frame_id(pipe->frame), frame);
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_int_equal(publications, before);
  assert_memory_equal(bins, exposure->histogram, sizeof(bins));

  _attempt(pipe, .75f, FALSE);
  assert_int_not_equal(dt_frame_id(pipe->frame), frame);
  assert_memory_equal(bins, exposure->histogram, sizeof(bins));
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_memory_not_equal(bins, exposure->histogram, sizeof(bins));
}

static void _received(dt_iop_module_t *module)
{
  assert_ptr_equal(module, exposure);
  if(module->preview_data->buf) received++;
}

static int _adjust(const dt_dev_pixelpipe_iop_t *piece, dt_halide_buffer_t *image,
                   const int *box, int channel, dt_iop_params_t *params)
{
  const int expected[4] = { 2, 3, 5, 6 };
  const int whole[4] = { 0, 0, 7, 7 };
  assert_memory_equal(box, channel ? expected : whole, sizeof(expected));
  const int k = box[1] * piece->processed_roi_in.width + box[0];
  const float *const input = dt_dev_pixelpipe_host(piece->pipe, image);
  *(float *)exposure->get_p(params, "exposure") = input[4*k+channel];
  return 0;
}

static void _adjustment(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  float *const ev = exposure->get_p(exposure->params, "exposure");
  const float original = *ev;
  const float corners[] = { 5.f, 6.f, 2.f, 3.f };
  dt_preview_request_adjustment(exposure, corners, 2, _adjust);
  _attempt(pipe, .25f, TRUE);
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_float_equal(*ev, original, 0.f);
  assert_non_null(exposure->preview_measurement);

  pixels[4*(3*8+2)+2] = .375f;
  _render(pipe, FALSE);
  assert_float_equal(*ev, original, 0.f);
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_float_equal(*ev, .375f, 0.f);
  assert_null(exposure->preview_measurement);

  // a newer selection and an uncommitted slider edit both supersede the proposal
  dt_preview_request_adjustment(exposure, NULL, 0, _adjust);
  _attempt(pipe, .5f, FALSE);
  dt_preview_request_adjustment(exposure, corners, 2, _adjust);
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_float_equal(*ev, .375f, 0.f);
  _render(pipe, FALSE);
  *ev = 2.f;
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_float_equal(*ev, 2.f, 0.f);
  assert_null(exposure->preview_measurement);
  *ev = original;
}

static int selected[4];
static int selections;

static int _select(const dt_dev_pixelpipe_iop_t *piece, dt_halide_buffer_t *image,
                   const int *box, int channel, dt_iop_params_t *params)
{
  selections++;
  memcpy(selected, box, sizeof(selected));
  return 0;
}

static gboolean _rotate(dt_iop_module_t *self, dt_dev_pixelpipe_iop_t *piece,
                        float *points, const size_t count)
{
  for(size_t k = 0; k < count; k++)
  {
    const float x = points[2*k], y = points[2*k+1];
    points[2*k] = 4.f + x - y;
    points[2*k+1] = (x + y) / 2.f;
  }
  return TRUE;
}

static void _selection(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  dt_dev_pixelpipe_iop_t *const display = pipe->nodes->next->data;
  display->iop_order = 20;
  display->module->distort_backtransform = _rotate;
  // the selected diagonal becomes vertical, the four corners still span seven columns
  const float box[] = { 2.f, 2.f, 5.f, 5.f };
  dt_preview_request_adjustment(exposure, box, 0, _select);
  _attempt(pipe, .25f, FALSE);
  dt_dev_pixelpipe_apply_observations(&dev);
  display->module->distort_backtransform = display->module->so->distort_backtransform;
  display->iop_order = display->module->iop_order;
  const int expected[] = { 1, 2, 7, 5 };
  assert_memory_equal(selected, expected, sizeof(expected));

  const float outside[] = { 9.f, 9.f, 12.f, 12.f };
  dt_preview_request_adjustment(exposure, outside, 0, _select);
  _attempt(pipe, .25f, FALSE);
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_int_equal(selections, 1);
  assert_null(exposure->preview_measurement);

  dt_dev_pixelpipe_iop_t *const piece = pipe->nodes->data;
  dt_preview_request_adjustment(exposure, NULL, 0, _select);
  piece->enabled = FALSE;
  _attempt(pipe, .5f, FALSE);
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_int_equal(selections, 1);
  assert_null(exposure->preview_measurement);
  piece->enabled = TRUE;
}

static float values[2];
static int applied;

static GBytes *_measure_pixel(const dt_dev_pixelpipe_iop_t *piece, dt_halide_buffer_t *image,
                             const dt_iop_params_t *params, const void *request)
{
  return g_bytes_new(dt_dev_pixelpipe_host(piece->pipe, image), sizeof(float));
}

static void _apply_pixel(dt_iop_module_t *module, const void *request, GBytes *answer)
{
  const int index = *(const int *)request;
  values[index] = *(const float *)g_bytes_get_data(answer, NULL);
  applied++;
  if(index == 0) dt_dev_invalidate_preview(module->dev);
}

static void _measurements(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  dt_dev_pixelpipe_iop_t *const piece = pipe->nodes->data;
  dt_iop_module_t *const display = g_list_last(dev.iop)->data;
  dt_develop_blend_params_t blend;
  dt_develop_blend_init_blend_parameters(&blend, DEVELOP_BLEND_CS_RGB_SCENE);
  blend.mask_mode = DEVELOP_MASK_ENABLED;
  blend.opacity = 0.f;
  float *const ev = exposure->get_p(exposure->params, "exposure");
  *ev = 1.f;
  dt_iop_commit_params(exposure, exposure->params, &blend, pipe, piece);
  _attempt(pipe, .125f, FALSE);
  dt_dev_pixelpipe_apply_observations(&dev);

  int slot = 0;
  dt_preview_request_measurement(exposure, TRUE, &slot, sizeof(slot), _measure_pixel, _apply_pixel);
  slot = 1;
  dt_preview_request_measurement(display, FALSE, &slot, sizeof(slot), _measure_pixel, _apply_pixel);
  _render(pipe, FALSE);
  assert_int_equal(applied, 0);
  assert_float_equal(dt_frame_pixels(pipe->frame)[0], .125f, 1e-6f);
  dt_dev_pixelpipe_apply_observations(&dev);
  *ev = 0.f;
  dt_iop_commit_params(exposure, exposure->params, exposure->blend_params, pipe, piece);
  piece->histogram_bins = 256;
  // the first answer used the unblended output. Its application superseded this frame
  assert_float_equal(values[0], .25f, 1e-6f);
  assert_int_equal(applied, 1);
  assert_non_null(display->preview_measurement);
  _attempt(pipe, .375f, FALSE);
  dt_dev_pixelpipe_apply_observations(&dev);
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_float_equal(values[1], .375f, 1e-6f);
  assert_int_equal(applied, 2);
  assert_null(display->preview_measurement);
}

static int _record_plane(dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  assert_non_null(call->output);
  float input[G_N_ELEMENTS(pixels)] DT_ALIGNED_ARRAY;
  const dt_halide_buffer_t view = { .buffer = *call->input };
  const int err = dt_halide_download(&view, input);
  if(err) return err;
  const dt_iop_roi_t *const roi = &piece->processed_roi_in;
  const size_t count = (size_t)roi->width * roi->height;
  float *const plane = dt_alloc_align_float(count);
  for(size_t k = 0; k < count; k++) plane[k] = input[4*k];
  dt_preview_data_record(piece, plane, roi->width, roi->height, 1);
  return 0;
}

static void _preview_plane(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  dt_dev_pixelpipe_iop_t *const piece = pipe->nodes->data;
  // retaining the display input makes the same cached plane observable on either target
  const dt_dev_pixelpipe_iop_t *const edit = pipe->edit;
  pipe->edit = pipe->nodes->next->data;
  _attempt(pipe, .25f, FALSE);
  dt_dev_pixelpipe_apply_observations(&dev);
  const int before = runs;
  dt_preview_data_alloc(&pd, exposure);
  pd.changed = _received;
  piece->readout_source = DT_DEV_READOUT_PREVIEW;
  piece->record_readout = _record_plane;

  // a new readout needs its producer even if the frame is cached
  _render(pipe, FALSE);
  assert_int_equal(runs, before + 1);
  assert_null(pd.buf);
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_true(dt_preview_data_is_fresh(&pd));
  assert_int_equal(received, 1);
  assert_int_equal(pd.width, 8);
  assert_int_equal(pd.height, 8);
  assert_float_equal(pd.buf[63], .25f, 0.f);

  // an unclaimed frame can be replaced by one using the same plane
  dt_preview_data_invalidate(&pd);
  _render(pipe, FALSE);
  _render(pipe, FALSE);
  assert_int_equal(runs, before + 1);
  assert_null(pd.buf);
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_int_equal(received, 2);
  assert_non_null(pd.buf);

  _attempt(pipe, .5f, TRUE);
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_int_equal(received, 2);
  assert_float_equal(pd.buf[63], .25f, 0.f);
  assert_false(dt_preview_data_is_fresh(&pd));
  _attempt(pipe, .75f, FALSE);
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_float_equal(pd.buf[63], .75f, 0.f);
  assert_int_equal(received, 3);

  piece->enabled = FALSE;
  _render(pipe, FALSE);
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_null(pd.buf);
  float sample_value;
  assert_false(dt_preview_data_get(&pd, 0, 0, 0, &sample_value));
  piece->enabled = TRUE;
  piece->readout_source = DT_DEV_READOUT_NONE;
  piece->record_readout = NULL;
  pipe->edit = edit;
  dt_preview_data_free(&pd);
}

static void _guide_identity(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  dt_dev_pixelpipe_iop_t *const piece = pipe->nodes->data;
  dt_preview_data_alloc(&pd, exposure);
  piece->readout_source = DT_DEV_READOUT_PREVIEW;
  piece->record_readout = _record_plane;
  piece->guide = 1;
  _attempt(pipe, .125f, FALSE);
  dt_dev_pixelpipe_apply_observations(&dev);
  GBytes *const first = g_bytes_ref(pd.value);

  // the rendered pixels change while the guide's inputs are identical
  float *const ev = exposure->get_p(exposure->params, "exposure");
  *ev = 1.f;
  dt_iop_commit_params(exposure, exposure->params, exposure->blend_params, pipe, piece);
  _render(pipe, FALSE);
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_float_equal(dt_frame_pixels(pipe->frame)[0], .25f, 1e-6f);
  assert_ptr_equal(pd.value, first);

  piece->guide++;
  _render(pipe, FALSE);
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_ptr_not_equal(pd.value, first);
  g_bytes_unref(first);
  dt_preview_data_free(&pd);
  piece->guide = 0;
  piece->readout_source = DT_DEV_READOUT_NONE;
  piece->record_readout = NULL;
  *ev = 0.f;
  dt_iop_commit_params(exposure, exposure->params, exposure->blend_params, pipe, piece);
}

static void _input_geometry(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  dt_dev_pixelpipe_iop_t *const piece = pipe->nodes->data;
  dt_preview_data_alloc(&pd, exposure);
  piece->readout_source = DT_DEV_READOUT_PREVIEW_GEOMETRY;
  *(float *)exposure->get_p(exposure->params, "exposure") = 1.f;
  dt_iop_commit_params(exposure, exposure->params, exposure->blend_params, pipe, piece);
  _attempt(pipe, .125f, FALSE);
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_non_null(pd.value);
  assert_null(pd.buf);
  assert_null(piece->readout);
  assert_int_equal(pd.components, 0);
  assert_int_equal(pd.frame_width, 8);
  assert_int_equal(pd.frame_height, 8);
  assert_int_equal(pd.roi.width, 8);
  assert_float_equal(dt_frame_pixels(pipe->frame)[0], .25f, 1e-6f);

  // a new grid can describe the same empty payload
  dt_dev_readout_t next = { .value = g_bytes_new(NULL, 0), .iop_order = 25,
                             .roi = { .x = 3, .y = 1, .width = 4, .height = 3, .scale = .5f } };
  dt_preview_data_apply(&pd, &next);
  assert_int_equal(pd.iop_order, 25);
  assert_memory_equal(&pd.roi, &next.roi, sizeof(pd.roi));
  g_bytes_unref(next.value);
  dt_preview_data_free(&pd);
  piece->readout_source = DT_DEV_READOUT_NONE;
  *(float *)exposure->get_p(exposure->params, "exposure") = 0.f;
  dt_iop_commit_params(exposure, exposure->params, exposure->blend_params, pipe, piece);
  piece->histogram_bins = 256;
}

static void _panel_demand(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  dt_dev_pixelpipe_iop_t *const piece = pipe->nodes->data;
  dt_preview_data_alloc(&pd, exposure);
  piece->readout_source = DT_DEV_READOUT_PREVIEW_GEOMETRY;
  exposure->expanded = FALSE;
  _attempt(pipe, .375f, FALSE);
  dt_dev_pixelpipe_apply_observations(&dev);
  const dt_hash_t key = pipe->backbuf_hash;
  assert_null(pd.value);
  assert_null(piece->readout);
  assert_null(exposure->histogram);

  // opening the panel adds consumers without changing the photograph
  exposure->expanded = TRUE;
  const int before = runs;
  _render(pipe, FALSE);
  assert_null(pd.value);
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_int_equal(pipe->backbuf_hash, key);
  assert_non_null(pd.value);
  assert_null(pd.buf);
  assert_null(piece->readout);
  assert_int_equal(runs, before);
  assert_non_null(exposure->histogram);

  exposure->expanded = FALSE;
  _attempt(pipe, .625f, FALSE);
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_null(pd.value);
  assert_null(exposure->histogram);
  dev.gui_module = exposure;
  _render(pipe, FALSE);
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_non_null(pd.value);
  assert_null(pd.buf);
  dev.gui_module = NULL;
  exposure->expanded = TRUE;
  piece->readout_source = DT_DEV_READOUT_NONE;
  dt_preview_data_free(&pd);
}

static int _fail_process(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  return halide_error_code_generic_error;
}

static void _failed_analysis(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  _attempt(pipe, .25f, FALSE);
  dt_dev_pixelpipe_apply_observations(&dev);
  const uint32_t previous = dt_frame_id(pipe->frame);
  const int before = publications;
  dt_dev_pixelpipe_cache_flush(pipe);
  for(size_t k = 0; k < G_N_ELEMENTS(pixels); k++) pixels[k] = .75f;

  dt_dev_pixelpipe_iop_t *const producer = pipe->nodes->data;
  producer->process_halide = _fail_process;
  dt_dev_pixelpipe_capture_observations(&dev, pipe);
  g_atomic_int_set(&pipe->status, DT_DEV_PIXELPIPE_RUNNING);
  const gboolean stopped = dt_dev_pixelpipe_process(pipe, &dev, 0, 0, 8, 8, 1.f);
  dt_atomic_set_int(&pipe->shutdown, DT_DEV_PIXELPIPE_STOP_NO);
  producer->process_halide = _process;
  assert_true(stopped);
  assert_false(pipe->plan_complete);
  assert_int_equal(dt_frame_id(pipe->frame), previous);
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_int_equal(publications, before);

  _render(pipe, FALSE);
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_int_equal(publications, before + 1);
  assert_float_equal(dt_frame_pixels(pipe->frame)[0], .75f, 1e-6f);
}

static void _refresh_histogram(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  _attempt(pipe, .25f, FALSE);
  dt_dev_pixelpipe_apply_observations(&dev);
  uint32_t bins[4 * 256];
  memcpy(bins, exposure->histogram, sizeof(bins));

  for(size_t i = 0; i < G_N_ELEMENTS(pixels); i++) pixels[i] = .75f;
  dt_dev_pixelpipe_cache_request(pipe, 0);
  _render(pipe, FALSE);
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_memory_not_equal(bins, exposure->histogram, sizeof(bins));
}

static void _arm_picker(void)
{
  sample.point[0] = .5f;
  dev.gui_module = picker.module = exposure;
  picker.picker_cst = IOP_CS_RGB;
  lib.proxy.colorpicker.primary_sample = &sample;
  lib.proxy.colorpicker.picker_proxy = &picker;
  exposure->request_color_pick = DT_REQUEST_COLORPICK_MODULE;
  exposure->picked_color[0] = -1.f;
}

static gboolean _flip(dt_iop_module_t *self, dt_dev_pixelpipe_iop_t *piece,
                      float *points, const size_t count)
{
  for(size_t k = 0; k < count; k++) points[2*k] = 7.f - points[2*k];
  return TRUE;
}

static void _offset(dt_iop_module_t *self, dt_dev_pixelpipe_iop_t *piece,
                    const dt_iop_roi_t *out, dt_iop_roi_t *in)
{
  *in = *out;
  in->x++;
}

static int _offset_pixels(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  return call->backend->copy_window(call->input, 1, 0, call->output);
}

static void _bound_coordinates(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  dt_dev_pixelpipe_iop_t *const producer = pipe->nodes->data;
  dt_dev_pixelpipe_iop_t *const flip = pipe->nodes->next->data;
  dt_iop_module_t *const display = flip->module;
  dt_preview_data_alloc(&pd, exposure);
  producer->readout_source = DT_DEV_READOUT_PREVIEW;
  producer->record_readout = _record_plane;
  producer->iop_order = 10;
  flip->iop_order = 20;
  display->distort_transform = display->distort_backtransform = _flip;
  display->modify_roi_in = _offset;
  flip->process_halide = _offset_pixels;
  for(int k = 0; k < 64; k++)
    for_four_channels(c) pixels[4*k+c] = (k % 8) * .125f;
  _arm_picker();
  sample.point[0] = .25f;

  // the editor has moved exposure past the flip since the preview bound
  exposure->iop_order = 30;
  dt_dev_pixelpipe_cache_flush(pipe);
  _render(pipe, FALSE);
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_float_equal(exposure->picked_color[0], .25f, 1e-6f);
  assert_float_equal(exposure->picked_output_color[0], .25f, 1e-6f);

  // canvas x=2 maps to image x=5, column 4 of the plane starting at x=1
  size_t x, y;
  assert_true(dt_preview_data_position(&pd, .25f, .5f, &x, &y));
  assert_int_equal(x, 4);
  assert_int_equal(y, 4);
  assert_float_equal(pd.buf[y * pd.width + x], .625f, 0.f);
  assert_false(dt_preview_data_position(&pd, 1.f, .5f, &x, &y));
  dt_preview_data_free(&pd);
  producer->readout_source = DT_DEV_READOUT_NONE;
  producer->record_readout = NULL;
  producer->iop_order = exposure->iop_order = 0;
  flip->iop_order = display->iop_order;
  display->distort_transform = display->so->distort_transform;
  display->distort_backtransform = display->so->distort_backtransform;
  display->modify_roi_in = display->so->modify_roi_in;
  flip->process_halide = display->process_halide;
}

static void _without_gamma(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  dt_dev_pixelpipe_iop_t *const gamma = g_list_last(pipe->nodes)->data;
  for(int enabled = 1; enabled >= 0; enabled--)
  {
    gamma->enabled = enabled;
    dt_dev_pixelpipe_capture_observations(&dev, pipe);
    g_atomic_int_set(&pipe->status, DT_DEV_PIXELPIPE_RUNNING);
    assert_false(dt_dev_pixelpipe_process_no_gamma(pipe, &dev, 0, 0, 8, 8, 1.f));
    dt_atomic_set_int(&pipe->shutdown, DT_DEV_PIXELPIPE_STOP_NO);
    assert_ptr_equal(pipe->halide, darktable.compute_backend);
    assert_false(gamma->plan.active);
    assert_int_equal(gamma->enabled, enabled);
  }
  gamma->enabled = TRUE;
}

static void _picker(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  _arm_picker();
  _attempt(pipe, .25f, TRUE);
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_float_equal(exposure->picked_color[0], -1.f, 0.f);

  _attempt(pipe, .25f, FALSE);
  sample.point[0] = .75f;
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_float_equal(exposure->picked_color[0], -1.f, 0.f);

  _attempt(pipe, .5f, FALSE);
  assert_float_equal(exposure->picked_color[0], -1.f, 0.f);
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_float_equal(exposure->picked_color[0], .5f, 1e-6f);
  assert_float_equal(exposure->picked_output_color[0], .5f, 1e-6f);
}

static void _requests(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  _arm_picker();
  _attempt(pipe, .5f, FALSE);
  dt_dev_invalidate(&dev);
  assert_int_equal(dt_pipe_status(pipe), DT_DEV_PIXELPIPE_VALID);
  assert_int_equal(dt_pipe_status(dev.full.pipe), DT_DEV_PIXELPIPE_DIRTY);

  // a delayed GTK callback must not consume superseded data
  dt_dev_invalidate_preview(&dev);
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_float_equal(exposure->picked_color[0], -1.f, 0.f);
  assert_false(dt_pipe_accept(pipe));
  assert_int_equal(dt_pipe_status(pipe), DT_DEV_PIXELPIPE_DIRTY);
}

static void _samples(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  _arm_picker();
  lib.proxy.colorpicker.live_samples = g_slist_append(NULL, &live);
  sample.result.display[DT_PICK_MEAN][0] = -1.f;
  replacement.result.display[DT_PICK_MEAN][0] = -2.f;
  _attempt(pipe, .625f, FALSE);
  assert_float_equal(replacement.result.display[DT_PICK_MEAN][0], -2.f, 0.f);
  assert_float_equal(sample.result.display[DT_PICK_MEAN][0], -1.f, 0.f);
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_float_equal(sample.result.display[DT_PICK_MEAN][0], .625f, 1e-6f);
  assert_float_equal(replacement.result.display[DT_PICK_MEAN][0], -2.f, 0.f);
  assert_int_equal(dt_pipe_status(pipe), DT_DEV_PIXELPIPE_DIRTY);

  _attempt(pipe, .25f, FALSE);
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_float_equal(replacement.result.display[DT_PICK_MEAN][0], .25f, 1e-6f);
  const dt_picker_result_t previous = replacement.result;
  _attempt(pipe, .75f, FALSE);
  replacement.locked = TRUE;
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_memory_equal(&replacement.result, &previous, sizeof(previous));
  _attempt(pipe, .125f, FALSE);
  replacement.locked = FALSE;
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_memory_equal(&replacement.result, &previous, sizeof(previous));
  _attempt(pipe, .5f, FALSE);
  replacement.point[0] = .25f;
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_memory_equal(&replacement.result, &previous, sizeof(previous));
  _attempt(pipe, .875f, FALSE);
  g_clear_pointer(&lib.proxy.colorpicker.live_samples, g_slist_free);
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_memory_equal(&replacement.result, &previous, sizeof(previous));
}

static void _restriction(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  _arm_picker();
  picker.module = NULL;
  lib.proxy.colorpicker.restrict_histogram = TRUE;
  const int before = publications;
  _attempt(pipe, .25f, FALSE);
  const dt_hash_t hash = pipe->backbuf_hash;
  assert_int_equal(measured.crop_x, 4);
  assert_int_equal(measured.crop_y, 4);
  assert_int_equal(measured.crop_right, 3);
  assert_int_equal(measured.crop_bottom, 3);
  sample.point[0] = .25f;
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_int_equal(publications, before);

  const int processed = runs;
  const uint64_t hits = pipe->cache.hits;
  _render(pipe, FALSE);
  assert_true(pipe->cache.hits > hits);
  assert_int_equal(runs, processed);
  assert_int_equal(pipe->backbuf_hash, hash);
  assert_int_equal(measured.crop_x, 2);
  lib.proxy.colorpicker.restrict_histogram = FALSE;
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_int_equal(publications, before);

  _attempt(pipe, .25f, FALSE);
  assert_int_equal(measured.crop_x, 0);
  assert_int_equal(measured.crop_right, 0);
  assert_int_equal(pipe->backbuf_hash, hash);
  dt_dev_pixelpipe_apply_observations(&dev);
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_int_equal(publications, before + 1);

  lib.proxy.colorpicker.restrict_histogram = TRUE;
  sample.size = DT_LIB_COLORPICKER_SIZE_BOX;
  const dt_pickerbox_t box = { .125f, .25f, .625f, .25f, .125f, .75f, .625f, .75f };
  memcpy(sample.box, box, sizeof(box));
  _attempt(pipe, .5f, FALSE);
  assert_int_equal(measured.crop_x, 1);
  assert_int_equal(measured.crop_y, 2);
  assert_int_equal(measured.crop_right, 3);
  assert_int_equal(measured.crop_bottom, 2);
  dev.image_storage.id++;
  dt_dev_pixelpipe_apply_observations(&dev);
  dev.image_storage.id--;
  assert_int_equal(publications, before + 1);

  // a crop can leave the selection outside the measured image
  sample.size = DT_LIB_COLORPICKER_SIZE_POINT;
  sample.point[0] = 1.f;
  _attempt(pipe, .25f, FALSE);
  assert_int_equal(measured.width - measured.crop_x - measured.crop_right, 0);
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_int_equal(dt_pipe_status(pipe), DT_DEV_PIXELPIPE_VALID);
}

static void _uncached_preview(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  _arm_picker();
  sample.size = DT_LIB_COLORPICKER_SIZE_POINT;
  sample.pick_output = TRUE;
  lib.proxy.colorpicker.restrict_histogram = FALSE;
  _attempt(pipe, .75f, FALSE);
  dt_dev_pixelpipe_apply_observations(&dev);
  uint32_t bins[4 * 256];
  memcpy(bins, exposure->histogram, sizeof(bins));
  float frame[8 * 8 * 4];
  memcpy(frame, dt_frame_pixels(pipe->frame), sizeof(frame));

  const int entries = pipe->cache.entries;
  dt_dev_pixelpipe_cache_cleanup(pipe);
  assert_true(dt_dev_pixelpipe_cache_init(pipe, DT_PIPECACHE_MIN));
  _attempt(pipe, .25f, FALSE);
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_memory_not_equal(bins, exposure->histogram, sizeof(bins));
  const uint32_t previous = dt_frame_id(pipe->frame);

  // replacing the source under the same key exposes any retained reduction
  for(size_t i = 0; i < G_N_ELEMENTS(pixels); i++) pixels[i] = .75f;
  _render(pipe, FALSE);
  dt_dev_pixelpipe_apply_observations(&dev);
  const uint64_t hits = pipe->cache.hits;
  dt_dev_pixelpipe_cache_cleanup(pipe);
  assert_true(dt_dev_pixelpipe_cache_init(pipe, entries));
  assert_int_equal(hits, 0);
  assert_int_not_equal(previous, dt_frame_id(pipe->frame));
  assert_memory_equal(frame, dt_frame_pixels(pipe->frame), sizeof(frame));
  assert_float_equal(exposure->picked_color[0], .75f, 1e-6f);
  assert_memory_equal(bins, exposure->histogram, sizeof(bins));
}

static void _denoised_picker(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  _arm_picker();
  sample.size = DT_LIB_COLORPICKER_SIZE_POINT;
  sample.denoise = TRUE;
  sample.pick_output = TRUE;
  memset(pixels, 0, sizeof(pixels));
  pixels[4 * (4 * 8 + 4)] = 1.f;
  dt_iop_commit_params(exposure, exposure->default_params, exposure->default_blendop_params,
                       pipe, pipe->nodes->data);

  // a single selected pixel still needs the neighbors of the B-spline filter
  const float expected = (6.f / 16.f) * (6.f / 16.f);
  dt_dev_pixelpipe_cache_flush(pipe);
  _render(pipe, FALSE);
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_float_equal(exposure->picked_color[0], expected, 1e-6f);
  assert_float_equal(exposure->picked_output_color[0], expected, 1e-6f);
  if(dt_halide_on_device(pipe->halide))
  {
    const int before = runs;
    dt_dev_pixelpipe_cache_flush(pipe);
    fail_device = TRUE;
    _render(pipe, FALSE);
    fail_device = FALSE;
    dt_dev_pixelpipe_apply_observations(&dev);
    assert_int_equal(runs, before + 2);
    assert_float_equal(exposure->picked_color[0], expected, 1e-6f);
    assert_float_equal(exposure->picked_output_color[0], expected, 1e-6f);
  }
  sample.denoise = FALSE;
}

static void _warm_picker(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  _arm_picker();
  sample.denoise = FALSE;
  sample.size = DT_LIB_COLORPICKER_SIZE_POINT;
  sample.pick_output = TRUE;
  lib.proxy.colorpicker.restrict_histogram = FALSE;
  dt_dev_pixelpipe_cache_flush(pipe);
  for(size_t k = 0; k < 64; k++)
    for_four_channels(c)
      pixels[4*k+c] = k % 8 < 4 ? .25f : .75f;
  sample.point[0] = .25f;
  _render(pipe, FALSE);
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_float_equal(exposure->picked_color[0], .25f, 1e-6f);
  const dt_hash_t hash = pipe->backbuf_hash;
  float frame[8 * 8 * 4];
  memcpy(frame, dt_frame_pixels(pipe->frame), sizeof(frame));
  uint32_t bins[4 * 256];
  memcpy(bins, exposure->histogram, sizeof(bins));
  memset(exposure->histogram, 0, sizeof(bins));

  sample.point[0] = .75f;
  _render(pipe, FALSE);
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_int_equal(pipe->backbuf_hash, hash);
  assert_float_equal(exposure->picked_color[0], .75f, 1e-6f);
  assert_float_equal(exposure->picked_output_color[0], .75f, 1e-6f);
  assert_memory_equal(bins, exposure->histogram, sizeof(bins));
  assert_memory_equal(frame, dt_frame_pixels(pipe->frame), sizeof(frame));
}

static void _picker_space(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  dt_develop_blend_params_t blend;
  dt_develop_blend_init_blend_parameters(&blend, DEVELOP_BLEND_CS_LAB);
  blend.mask_mode = DEVELOP_MASK_ENABLED;
  dt_iop_commit_params(exposure, exposure->default_params, &blend, pipe, pipe->nodes->data);
  _arm_picker();
  sample.pick_output = TRUE;
  _attempt(pipe, .18f, FALSE);
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_float_equal(exposure->picked_color[0], .18f, 1e-5f);
  assert_float_equal(exposure->picked_output_color[0], .18f, 1e-5f);

  // the same unblended samples expressed in the mask picker's space
  picker.picker_cst = IOP_CS_LCH;
  _render(pipe, FALSE);
  dt_dev_pixelpipe_apply_observations(&dev);
  const float lightness = 116.f * cbrtf(.18f) - 16.f;
  assert_float_equal(exposure->picked_color[0], lightness, .01f);
  assert_float_equal(exposure->picked_output_color[0], lightness, .01f);
}

static void _cached_input(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  _arm_picker();
  sample.size = DT_LIB_COLORPICKER_SIZE_POINT;
  sample.pick_output = FALSE;
  dt_dev_pixelpipe_cache_flush(pipe);
  dt_dev_pixelpipe_cleanup_nodes(pipe);
  dev.gui_attached = FALSE;
  dt_iop_module_t *const prefix = calloc(1, sizeof(*prefix));
  assert_false(dt_iop_load_module_by_so(prefix, dt_iop_get_module_so("exposure"), &dev));
  prefix->enabled = TRUE;
  prefix->multi_priority = 1;
  dev.iop = g_list_prepend(dev.iop, prefix);
  dt_iop_module_t *const suffix = calloc(1, sizeof(*suffix));
  assert_false(dt_iop_load_module_by_so(suffix, dt_iop_get_module_so("exposure"), &dev));
  suffix->enabled = TRUE;
  suffix->multi_priority = 2;
  dev.iop = g_list_insert_before(dev.iop, g_list_last(dev.iop), suffix);
  dt_test_catalog_create_nodes(pipe, &dev);
  dt_dev_pixelpipe_iop_t *const first = pipe->nodes->data;
  dt_dev_pixelpipe_iop_t *const second = pipe->nodes->next->data;
  dt_iop_commit_params(suffix, suffix->default_params, suffix->default_blendop_params,
                       pipe, pipe->nodes->next->next->data);
  *(float *)prefix->get_p(prefix->default_params, "exposure") = 1.f;
  dt_iop_commit_params(prefix, prefix->default_params, prefix->default_blendop_params, pipe, first);
  *(float *)exposure->get_p(exposure->default_params, "exposure") = 1.f;
  dt_develop_blend_params_t blend;
  dt_develop_blend_init_blend_parameters(&blend, DEVELOP_BLEND_CS_RGB_SCENE);
  blend.mask_mode = DEVELOP_MASK_ENABLED;
  blend.opacity = 0.f;
  dt_iop_commit_params(exposure, exposure->default_params, &blend, pipe, second);
  dev.gui_attached = TRUE;
  lib.proxy.colorpicker.picker_proxy = NULL;
  // keep the edited operation's input on its processing target
  pipe->edit = second;
  _attempt(pipe, .125f, FALSE);
  dt_dev_pixelpipe_apply_observations(&dev);
  const dt_hash_t key = dt_dev_pixelpipe_piece_hash(first, &first->processed_roi_out, TRUE);
  assert_true(dt_dev_pixelpipe_cache_available(pipe, key, sizeof(pixels)));

  // ask for a histogram and input sample after the image was cached
  const uint64_t hits = pipe->cache.hits;
  const int before = runs;
  second->process_halide = _process;
  dt_dev_pixelpipe_iop_t *const third = pipe->nodes->next->next->data;
  third->process_halide = _process;
  second->histogram_bins = 256;
  _arm_picker();
  _render(pipe, FALSE);
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_float_equal(exposure->picked_color[0], .25f, 1e-6f);
  assert_int_equal(exposure->histogram_stats.pixels, 64);
  assert_true(pipe->cache.hits > hits);
  assert_int_equal(runs, before);

  // the cached blended result is .25, the requested pre-blend value is .5
  sample.pick_output = TRUE;
  _render(pipe, FALSE);
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_float_equal(exposure->picked_output_color[0], .5f, 1e-6f);
  assert_float_equal(dt_frame_pixels(pipe->frame)[0], .25f, 1e-6f);
  assert_int_equal(runs, before + 1);

  // repeated sampling must preserve the retained input
  dt_iop_commit_params(exposure, exposure->default_params, exposure->default_blendop_params, pipe, second);
  _render(pipe, FALSE);
  dt_dev_pixelpipe_apply_observations(&dev);
  const int changed = runs;
  for(int i = 0; i < 8; i++)
  {
    sample.point[0] = (i + .5f) / 8.f;
    _render(pipe, FALSE);
    dt_dev_pixelpipe_apply_observations(&dev);
    assert_float_equal(exposure->picked_color[0], .25f, 1e-6f);
    assert_float_equal(exposure->picked_output_color[0], .5f, 1e-6f);
    assert_true(dt_dev_pixelpipe_cache_available(pipe, key, sizeof(pixels)));
  }
  assert_int_equal(runs, changed + 8);
}

int main(int argc, char *argv[])
{
  const int init = dt_test_catalog_init(argc > 1 ? argv[1] : NULL);
  if(init) return init;
  const struct CMUnitTest tests[] = {
    cmocka_unit_test(_superseded),
    cmocka_unit_test(_preview_plane),
    cmocka_unit_test(_guide_identity),
    cmocka_unit_test(_input_geometry),
    cmocka_unit_test(_panel_demand),
    cmocka_unit_test(_adjustment),
    cmocka_unit_test(_selection),
    cmocka_unit_test(_measurements),
    cmocka_unit_test(_failed_analysis),
    cmocka_unit_test(_refresh_histogram),
    cmocka_unit_test(_without_gamma),
    cmocka_unit_test(_bound_coordinates),
    cmocka_unit_test(_picker),
    cmocka_unit_test(_requests),
    cmocka_unit_test(_samples),
    cmocka_unit_test(_restriction),
    cmocka_unit_test(_uncached_preview)
  };
  const struct CMUnitTest pickers[] = {
    cmocka_unit_test(_denoised_picker),
    cmocka_unit_test(_warm_picker),
    cmocka_unit_test(_picker_space),
    cmocka_unit_test(_cached_input)
  };
  int rc = cmocka_run_group_tests(tests, _setup, _teardown);
  if(!rc) rc = cmocka_run_group_tests(pickers, _setup, _teardown);
  dt_test_catalog_teardown(NULL);
  return rc;
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
