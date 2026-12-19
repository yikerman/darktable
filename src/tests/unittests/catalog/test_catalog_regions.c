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
#include <glib/gstdio.h>

#include "catalog_fixture.h"
#include "common/iop_profile.h"
#include "develop/blend.h"
#include "develop/frame.h"
#include "develop/pixelpipe.h"
#include "develop/tiling.h"
#include "halide/kernels.h"

#ifdef _WIN32
#include "win/main_wrapper.h"
#endif

static dt_develop_t dev;
static dt_develop_t *saved;
static dt_iop_module_t *exposure;
static float pixels[32 * 16 * 4] DT_ALIGNED_ARRAY;
static int runs, formats;
static gboolean interrupt, cancel;

static int _process(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  assert_ptr_equal(call->backend, darktable.compute_backend);
  runs++;
  const int err = piece->module->process_halide(piece, call);
  if(cancel) dt_dev_pixelpipe_set_shutdown(piece->pipe, DT_DEV_PIXELPIPE_STOP_NODES);
  return err;
}

static int _report(dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  dt_dev_pixelpipe_record_result(piece, &piece->linear.scale, sizeof(piece->linear.scale));
  if(interrupt)
  {
    dt_pipe_request(piece->pipe);
    assert_true(dt_dev_piece_shutdown(piece, TRUE));
  }
  return 0;
}

static void _format(dt_iop_module_t *self, dt_dev_pixelpipe_t *pipe,
                    dt_dev_pixelpipe_iop_t *piece, dt_iop_buffer_dsc_t *format)
{
  formats++;
  self->so->output_format(self, pipe, piece, format);
  format->processed_maximum[1] += 0.25f;
}

static void _commit(dt_dev_pixelpipe_t *pipe, const float ev, const gboolean masked)
{
  *(float *)exposure->get_p(exposure->default_params, "exposure") = ev;
  dt_develop_blend_params_t blend;
  dt_develop_blend_init_blend_parameters(&blend, DEVELOP_BLEND_CS_RGB_SCENE);
  if(masked)
  {
    blend.mask_mode = DEVELOP_MASK_ENABLED;
    blend.opacity = 50.f;
  }
  dt_iop_commit_params(exposure, exposure->default_params, &blend, pipe, pipe->nodes->data);
  dt_dev_pixelpipe_get_dimensions(pipe, &dev, pipe->iwidth, pipe->iheight,
                                  &pipe->processed_width, &pipe->processed_height);
}

static int _setup(void **state)
{
  saved = darktable.develop;
  dt_dev_init(&dev, TRUE);
  dev.gui_attached = FALSE;
  darktable.develop = &dev;
  dev.image_storage.id = dt_test_catalog_image("mire1.cr2");
  dev.image_storage.buf_dsc = (dt_iop_buffer_dsc_t){
    .channels = 4, .datatype = TYPE_FLOAT, .cst = IOP_CS_RGB
  };
  exposure = calloc(1, sizeof(*exposure));
  assert_false(dt_iop_load_module_by_so(exposure, dt_iop_get_module_so("exposure"), &dev));
  exposure->enabled = TRUE;
  exposure->output_format = _format;
  dev.iop = g_list_append(NULL, exposure);
  for(size_t i = 0; i < G_N_ELEMENTS(pixels); i++) pixels[i] = (float)(i % 509) / 2048.f;
  dt_dev_pixelpipe_t *const pipe = dev.full.pipe;
  dt_dev_pixelpipe_cache_cleanup(pipe);
  assert_true(dt_dev_pixelpipe_cache_init(pipe, DT_PIPECACHE_SCREEN));
  dt_dev_pixelpipe_set_input(pipe, &dev, pixels, 32, 16, 1.f);
  dt_test_catalog_create_nodes(pipe, &dev);
  dt_dev_pixelpipe_iop_t *const piece = pipe->nodes->data;
  piece->process_halide = _process;
  piece->record_readout = _report;
  dt_ioppr_set_pipe_work_profile_info(&dev, pipe, DT_COLORSPACE_LIN_REC2020, "", INTENT_RELATIVE_COLORIMETRIC);
  pipe->input_profile_info = pipe->work_profile_info;
  *state = pipe;
  return 0;
}

static int _teardown(void **state)
{
  dt_dev_cleanup(&dev);
  darktable.develop = saved;
  return 0;
}

static const float *_render(dt_dev_pixelpipe_t *pipe, const int x, const int y,
                            const int w, const int h, const float scale)
{
  g_atomic_int_set(&pipe->status, DT_DEV_PIXELPIPE_RUNNING);
  const int before = formats;
  assert_false(dt_dev_pixelpipe_process(pipe, &dev, x, y, w, h, scale));
  assert_int_equal(formats, before + 1);
  dt_atomic_set_int(&pipe->shutdown, DT_DEV_PIXELPIPE_STOP_NO);
  assert_ptr_equal(pipe->halide, darktable.compute_backend);
  return dt_frame_pixels(pipe->frame);
}

static void _frame_storage(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  dt_dev_pixelpipe_cache_flush(pipe);
  _commit(pipe, 0.f, FALSE);
  const float *const original = _render(pipe, 0, 0, 32, 16, 1.f);
  dt_frame_t *const held = dt_frame_ref(pipe->frame);
  dt_iop_buffer_dsc_t format;
  dt_halide_buffer_t *const delivery =
    dt_dev_pixelpipe_cache_read(pipe, pipe->backbuf_hash, sizeof(pixels), &format);
  assert_non_null(delivery);
  assert_ptr_equal(original, delivery->buffer.host);
  cairo_surface_t *const surface = dt_frame_surface(held, NULL);
  assert_non_null(surface);
  assert_ptr_equal(_render(pipe, 0, 0, 32, 16, 1.f), original);
  assert_int_not_equal(dt_frame_id(held), dt_frame_id(pipe->frame));
  assert_ptr_equal(dt_frame_surface(pipe->frame, NULL), surface);

  // rotate both working slots, then drop the cache while the display still owns a frame
  float expected[32 * 16 * 4];
  memcpy(expected, original, sizeof(expected));
  for(int i = 1; i <= 3; i++)
  {
    _commit(pipe, (float)i, FALSE);
    assert_ptr_not_equal(_render(pipe, 0, 0, 32, 16, 1.f), original);
  }
  dt_dev_pixelpipe_cache_flush(pipe);
  assert_memory_equal(dt_frame_pixels(held), expected, sizeof(expected));
  dt_frame_unref(held);
}

static void _windows(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  dt_dev_pixelpipe_cache_flush(pipe);
  _commit(pipe, 1.f, FALSE);
  float full[32 * 16 * 4];
  memcpy(full, _render(pipe, 0, 0, 32, 16, 1.f), sizeof(full));
  const dt_iop_roi_t windows[] = { { 0, 0, 16, 16, 1.f }, { 16, 0, 16, 8, 1.f },
                                  { 16, 8, 16, 8, 1.f }, { 8, 4, 16, 8, 1.f } };
  for(int k = 0; k < G_N_ELEMENTS(windows); k++)
  {
    const dt_iop_roi_t *const r = &windows[k];
    const float *const result = _render(pipe, r->x, r->y, r->width, r->height, r->scale);
    for(int y = 0; y < r->height; y++)
      assert_memory_equal(result + 4 * y * r->width, full + 4 * ((y + r->y) * 32 + r->x),
                          4 * r->width * sizeof(float));
  }
}

static void _undo(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  dt_dev_pixelpipe_cache_flush(pipe);
  _commit(pipe, 1.f, FALSE);
  _render(pipe, 0, 0, 32, 16, 1.f);
  const float maximum = pipe->backbuf_dsc.processed_maximum[0];
  const float measured = pipe->backbuf_dsc.processed_maximum[1];
  assert_true(measured > maximum);
  _commit(pipe, 2.f, FALSE);
  _render(pipe, 0, 0, 32, 16, 1.f);
  assert_true(pipe->backbuf_dsc.processed_maximum[0] > maximum);

  _commit(pipe, 1.f, FALSE);
  _render(pipe, 8, 4, 16, 8, 1.f);
  assert_float_equal(pipe->backbuf_dsc.processed_maximum[0], maximum, 0.f);
  assert_float_equal(pipe->backbuf_dsc.processed_maximum[1], measured, 0.f);
  _render(pipe, 0, 0, 32, 16, 1.f);
  const int before = runs;
  _render(pipe, 0, 0, 32, 16, 1.f);
  assert_int_equal(runs, before);
  assert_float_equal(pipe->backbuf_dsc.processed_maximum[1], measured, 0.f);
}

static void _blend_descriptor(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  dt_dev_pixelpipe_cache_flush(pipe);
  pipe->requested_view.focus = exposure;
  dt_dev_pixelpipe_change(pipe, &dev);
  _commit(pipe, 1.f, TRUE);
  const float half = _render(pipe, 0, 0, 32, 16, 1.f)[400];
  const float maximum = pipe->backbuf_dsc.processed_maximum[1];
  dt_dev_pixelpipe_iop_t *const piece = pipe->nodes->data;
  const dt_hash_t operation = piece->plan.operation;
  const dt_hash_t output = piece->plan.output;
  dt_develop_blend_params_t blend = *(dt_develop_blend_params_t *)piece->blendop_data;
  blend.opacity = 75.f;
  dt_iop_commit_params(exposure, exposure->default_params, &blend, pipe, piece);
  const float more = _render(pipe, 0, 0, 32, 16, 1.f)[400];
  assert_int_equal(piece->plan.operation, operation);
  assert_int_not_equal(piece->plan.output, output);
  assert_float_equal(half, 1.5f * pixels[400], 1e-6f);
  assert_float_equal(more, 1.75f * pixels[400], 1e-6f);
  assert_float_equal(pipe->backbuf_dsc.processed_maximum[1], maximum, 0.f);
  pipe->requested_view.focus = NULL;
  dt_dev_pixelpipe_change(pipe, &dev);
}

static void _cancellation(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  _commit(pipe, 1.f, FALSE);
  _render(pipe, 0, 0, 32, 16, 1.f);
  const uint32_t frame = dt_frame_id(pipe->frame);
  _commit(pipe, 2.f, FALSE);
  pipe->view.fast = TRUE;
  cancel = TRUE;
  g_atomic_int_set(&pipe->status, DT_DEV_PIXELPIPE_RUNNING);
  const gboolean aborted = dt_dev_pixelpipe_process(pipe, &dev, 0, 0, 32, 16, 1.f);
  cancel = FALSE;
  assert_true(aborted);
  assert_int_equal(dt_atomic_get_int(&pipe->shutdown), DT_DEV_PIXELPIPE_STOP_NODES);
  assert_int_equal(dt_frame_id(pipe->frame), frame);
  dt_atomic_set_int(&pipe->shutdown, DT_DEV_PIXELPIPE_STOP_NO);
  const int before = runs;
  _render(pipe, 0, 0, 32, 16, 1.f);
  assert_int_equal(runs, before + 1);
  pipe->view.fast = FALSE;
}

static void _refresh(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  dt_dev_pixelpipe_cache_flush(pipe);
  _commit(pipe, 1.f, FALSE);
  _render(pipe, 0, 0, 32, 16, 1.f);
  const int before = runs;

  // a later redraw must not cancel a pending refresh
  dt_dev_pixelpipe_cache_request(pipe, 0);
  dt_dev_pixelpipe_cache_request(pipe, INT_MAX);
  _render(pipe, 0, 0, 32, 16, 1.f);
  assert_int_equal(runs, before + 1);
  _render(pipe, 0, 0, 32, 16, 1.f);
  assert_int_equal(runs, before + 1);
}

static void _incompatible(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  dt_dev_pixelpipe_cache_flush(pipe);
  _commit(pipe, 1.f, FALSE);
  _render(pipe, 0, 0, 15, 16, 1.f);
  _render(pipe, 16, 0, 16, 16, 1.f);
  const int before = runs;
  _render(pipe, 8, 4, 16, 8, 1.f);
  assert_int_equal(runs, before + 1);
  _render(pipe, 0, 0, 32, 16, 1.f);
  _render(pipe, 0, 0, 16, 8, .5f);
  assert_int_equal(runs, before + 3);
  _commit(pipe, 2.f, FALSE);
  _render(pipe, 0, 0, 16, 8, 1.f);
  assert_int_equal(runs, before + 4);
  _commit(pipe, 1.f, TRUE);
  _render(pipe, 0, 0, 32, 16, 1.f);
  _render(pipe, 0, 0, 16, 8, 1.f);
  assert_int_equal(runs, before + 6);
}

static void _source_grid(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  dt_dev_pixelpipe_cache_flush(pipe);
  _commit(pipe, 0.f, FALSE);
  const float row = _render(pipe, 0, 0, 16, 8, 1.f)[4 * 16];
  // the same image id and rectangle now address a different source stride
  dt_dev_pixelpipe_set_input(pipe, &dev, pixels, 16, 8, 2.f);
  _commit(pipe, 0.f, FALSE);
  const float smaller = _render(pipe, 0, 0, 16, 8, 1.f)[4 * 16];
  dt_dev_pixelpipe_cache_flush(pipe);
  const float fresh = _render(pipe, 0, 0, 16, 8, 1.f)[4 * 16];
  assert_true(row != fresh);
  assert_float_equal(smaller, fresh, 0.f);
  const dt_dev_pixelpipe_iop_t *const piece = pipe->nodes->data;
  assert_int_equal(piece->iwidth, 16);
  assert_int_equal(piece->iheight, 8);
  assert_float_equal(piece->iscale, 2.f, 0.f);
  dt_dev_pixelpipe_set_input(pipe, &dev, pixels, 32, 16, 1.f);
}

static void _source_format(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  dt_dev_pixelpipe_cache_flush(pipe);
  _commit(pipe, 1.f, FALSE);
  _render(pipe, 0, 0, 32, 16, 1.f);
  dev.image_storage.buf_dsc.temperature.enabled = TRUE;
  dev.image_storage.buf_dsc.temperature.coeffs[0] = 2.f;
  dt_dev_pixelpipe_set_input(pipe, &dev, pixels, 32, 16, 1.f);
  _render(pipe, 0, 0, 32, 16, 1.f);
  assert_true(pipe->backbuf_dsc.temperature.enabled);
  assert_float_equal(pipe->backbuf_dsc.temperature.coeffs[0], 2.f, 0.f);
}

static void _accepted_result(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  dt_dev_pixelpipe_iop_t *const piece = pipe->nodes->data;
  dev.gui_attached = TRUE;
  dt_dev_pixelpipe_cache_flush(pipe);
  _commit(pipe, 1.f, FALSE);
  _render(pipe, 0, 0, 32, 16, 1.f);
  float scale;
  assert_false(dt_dev_pixelpipe_read_result(exposure, &scale, sizeof(scale)));

  const int before = runs;
  piece->readout_source = DT_DEV_READOUT_FULL;
  _render(pipe, 0, 0, 32, 16, 1.f);
  assert_true(dt_dev_pixelpipe_read_result(exposure, &scale, sizeof(scale)));
  assert_float_equal(scale, 2.f, 0.f);
  _render(pipe, 0, 0, 32, 16, 1.f);
  assert_int_equal(runs, before + 1);
  assert_true(dt_dev_pixelpipe_read_result(exposure, &scale, sizeof(scale)));

  // the next operation emits a value, then its frame is superseded
  const uint32_t frame = dt_frame_id(pipe->frame);
  const dt_iop_buffer_dsc_t format = pipe->backbuf_dsc;
  interrupt = TRUE;
  _commit(pipe, 2.f, FALSE);
  g_atomic_int_set(&pipe->status, DT_DEV_PIXELPIPE_RUNNING);
  const gboolean aborted = dt_dev_pixelpipe_process(pipe, &dev, 0, 0, 32, 16, 1.f);
  dt_atomic_set_int(&pipe->shutdown, DT_DEV_PIXELPIPE_STOP_NO);
  interrupt = FALSE;
  assert_true(aborted);
  assert_int_equal(dt_frame_id(pipe->frame), frame);
  assert_memory_equal(&pipe->backbuf_dsc, &format, sizeof(format));
  assert_false(dt_dev_pixelpipe_read_result(exposure, &scale, sizeof(scale)));

  // a worker cannot consume an edit until GTK has supplied the new view
  const int attempts = pipe->runs;
  dt_dev_process_image_job(&dev, &dev.full, pipe, -1);
  assert_int_equal(pipe->runs, attempts);
  assert_int_equal(dt_pipe_status(pipe), DT_DEV_PIXELPIPE_DIRTY);
  assert_int_equal(dt_frame_id(pipe->frame), frame);

  _render(pipe, 0, 0, 32, 16, 1.f);
  assert_true(dt_dev_pixelpipe_read_result(exposure, &scale, sizeof(scale)));
  assert_float_equal(scale, 4.f, 0.f);
  // a duplicate wakeup cannot publish the same request twice
  dt_dev_process_image_job(&dev, &dev.full, pipe, -1);
  assert_int_equal(pipe->runs, attempts + 1);
  assert_int_equal(dt_pipe_status(pipe), DT_DEV_PIXELPIPE_VALID);
  piece->readout_source = DT_DEV_READOUT_NONE;
  _render(pipe, 0, 0, 32, 16, 1.f);
  assert_false(dt_dev_pixelpipe_read_result(exposure, &scale, sizeof(scale)));
  dev.gui_attached = FALSE;
}

static void _retained_inputs(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  dt_dev_pixelpipe_cleanup_nodes(pipe);
  dt_iop_module_t *const window = calloc(1, sizeof(*window));
  dt_iop_module_t *const edit = calloc(1, sizeof(*edit));
  assert_false(dt_iop_load_module_by_so(window, dt_iop_get_module_so("demosaicscale"), &dev));
  assert_false(dt_iop_load_module_by_so(edit, dt_iop_get_module_so("exposure"), &dev));
  window->enabled = edit->enabled = TRUE;
  edit->multi_priority = 1;
  dev.iop = g_list_append(dev.iop, window);
  dev.iop = g_list_append(dev.iop, edit);
  pipe->image.flags = DT_IMAGE_RAW;
  dt_test_catalog_create_nodes(pipe, &dev);
  dt_dev_pixelpipe_iop_t *const first = pipe->nodes->data;
  first->process_halide = _process;
  dt_dev_pixelpipe_iop_t *const crop = pipe->nodes->next->data;
  dt_dev_pixelpipe_iop_t *const target = pipe->nodes->next->next->data;
  pipe->edit = target;
  dt_iop_commit_params(window, window->default_params, window->default_blendop_params, pipe, crop);
  dt_iop_commit_params(edit, edit->default_params, edit->default_blendop_params, pipe, target);
  _commit(pipe, 1.f, FALSE);

  float expected[8 * 8 * 4];
  memcpy(expected, _render(pipe, 8, 4, 8, 8, 1.f), sizeof(expected));
  dt_dev_pixelpipe_cache_flush(pipe);
  pipe->edit = NULL;
  _render(pipe, 0, 0, 16, 8, .5f);
  const int prepared = runs;
  pipe->edit = target;
  for(int x = 4; x <= 8; x += 4)
  {
    _render(pipe, x, 4, 8, 8, 1.f);
    assert_int_equal(runs, prepared);
  }
  assert_memory_equal(dt_frame_pixels(pipe->frame), expected, sizeof(expected));
  const dt_hash_t native = dt_dev_pixelpipe_piece_hash(first, &first->processed_roi_out, TRUE);
  assert_true(dt_dev_pixelpipe_cache_available(pipe, native, sizeof(pixels)));

  // navigation and editing share the same native prefix
  _render(pipe, 5, 4, 8, 8, 1.f);
  assert_true(dt_dev_pixelpipe_cache_available(pipe, native, sizeof(pixels)));
  const dt_hash_t window_key = dt_dev_pixelpipe_piece_hash(crop, &crop->processed_roi_out, TRUE);
  assert_true(dt_dev_pixelpipe_cache_available(pipe, window_key, sizeof(expected)));

  // drag and release must keep the settled input, including on cancellation
  pipe->view.interactive = TRUE;
  _render(pipe, 2, 2, 4, 4, .5f);
  const dt_hash_t feedback = dt_dev_pixelpipe_piece_hash(crop, &crop->processed_roi_out, TRUE);
  assert_true(dt_dev_pixelpipe_cache_available(pipe, feedback, sizeof(expected) / 4));
  assert_true(dt_dev_pixelpipe_cache_available(pipe, window_key, sizeof(expected)));
  assert_int_equal(runs, prepared);
  cancel = TRUE;
  _commit(pipe, 2.f, FALSE);
  g_atomic_int_set(&pipe->status, DT_DEV_PIXELPIPE_RUNNING);
  assert_true(dt_dev_pixelpipe_process(pipe, &dev, 2, 2, 4, 4, .5f));
  cancel = FALSE;
  dt_atomic_set_int(&pipe->shutdown, DT_DEV_PIXELPIPE_STOP_NO);
  _commit(pipe, 1.f, FALSE);
  pipe->view.interactive = FALSE;
  const int canceled = runs;
  _render(pipe, 5, 4, 8, 8, 1.f);
  assert_int_equal(runs, canceled);
  assert_false(dt_dev_pixelpipe_cache_available(pipe, feedback, sizeof(expected) / 4));
  assert_true(dt_dev_pixelpipe_cache_available(pipe, window_key, sizeof(expected)));
  assert_memory_equal(_render(pipe, 8, 4, 8, 8, 1.f), expected, sizeof(expected));
  assert_int_equal(runs, canceled);
  _commit(pipe, 2.f, FALSE);
  const float *const changed = _render(pipe, 8, 4, 8, 8, 1.f);
  assert_int_equal(runs, canceled + 1);
  assert_float_equal(changed[0], 2.f * expected[0], 1e-6f);
  _commit(pipe, 1.f, FALSE);

  // at native size the scaler's input and output are one value
  dt_dev_pixelpipe_cache_flush(pipe);
  const float *const native_result = _render(pipe, 0, 0, 32, 16, 1.f);
  assert_float_equal(native_result[4], 2.f * pixels[4], 1e-6f);
  assert_int_equal(pipe->cache.allmem, 2 * sizeof(pixels));

  // the host tiling allowance must not evict the shared half-scale input
  const size_t available = darktable.dtresources.available;
  darktable.dtresources.available = sizeof(pixels);
  dt_dev_pixelpipe_cache_flush(pipe);
  const dt_iop_roi_t view = { 3, 1, 8, 4, .5f };
  float reduced[8 * 4 * 4];
  memcpy(reduced, _render(pipe, 3, 1, 8, 4, .5f), sizeof(reduced));
  dt_dev_pixelpipe_cache_flush(pipe);
  pipe->edit = NULL;
  _render(pipe, 0, 3, 8, 4, .5f);
  assert_false(dt_dev_pixelpipe_cache_available(pipe, native, sizeof(pixels)));
  pipe->edit = target;
  const int scaled = runs;
  const float *const moved = _render(pipe, view.x, view.y, view.width, view.height, view.scale);
  darktable.dtresources.available = available;
  assert_int_equal(runs, scaled);
  assert_int_equal(crop->processed_roi_out.width, 16);
  assert_int_equal(crop->processed_roi_out.height, 8);
  assert_false(dt_dev_pixelpipe_cache_available(pipe, native, sizeof(pixels)));
  for(size_t i = 0; i < G_N_ELEMENTS(reduced); i++)
    assert_float_equal(moved[i], reduced[i], 1e-6f);

  // a detail plane follows the same scaling and window as the pixels
  float mask[32 * 16];
  for(int i = 0; i < 32 * 16; i++) mask[i] = 2.f * pixels[4*i];
  const dt_iop_buffer_dsc_t plane = { .channels = 1, .datatype = TYPE_FLOAT };
  dt_halide_buffer_t *const source = dt_halide_wrap(&first->processed_roi_out, mask, &plane);
  pipe->detail_source = first;
  dt_halide_buffer_t *const selection = dt_dev_distort_detail_mask(target, source);
  pipe->detail_source = NULL;
  assert_non_null(selection);
  assert_int_equal(selection->shape[0].extent, view.width);
  assert_int_equal(selection->shape[1].extent, view.height);
  const float *const coverage = dt_halide_host(selection);
  for(int i = 0; i < view.width * view.height; i++)
    assert_float_equal(coverage[i], CLIP(reduced[4*i]), 1e-5f);
  dt_halide_free(selection);
  dt_halide_free(source);

  dt_dev_pixelpipe_cache_flush(pipe);
  assert_memory_equal(_render(pipe, 8, 4, 8, 8, 1.f), expected, sizeof(expected));
  const dt_hash_t key = dt_dev_pixelpipe_piece_hash(crop, &crop->processed_roi_out, TRUE);
  assert_true(dt_dev_pixelpipe_cache_available(pipe, key, sizeof(expected)));
  *(float *)edit->get_p(edit->default_params, "exposure") = 1.f;
  dt_iop_commit_params(edit, edit->default_params, edit->default_blendop_params, pipe, target);
  const int cached = runs;
  const float *const brighter = _render(pipe, 8, 4, 8, 8, 1.f);
  assert_int_equal(runs, cached);
  assert_float_equal(brighter[0], 2.f * expected[0], 1e-5f);

  // a whole-image operation after the edit consumes the same input on each pan
  dt_dev_pixelpipe_cache_flush(pipe);
  crop->region = DT_DEV_REGION_WHOLE;
  pipe->edit = first;
  _render(pipe, 4, 4, 8, 8, 1.f);
  const int pans = runs;
  const float *const moved_back = _render(pipe, 8, 4, 8, 8, 1.f);
  assert_int_equal(runs, pans);
  assert_float_equal(moved_back[0], 2.f * expected[0], 1e-5f);
}

// make the same small tile fit on machines with different memory budgets
static void _tile_limits(dt_iop_module_t *self, dt_dev_pixelpipe_iop_t *piece,
                         const dt_iop_roi_t *in, const dt_iop_roi_t *out, dt_develop_tiling_t *t)
{
  const float tile = 256.f * sizeof(float);
  *t = (dt_develop_tiling_t){ .factor = dt_get_available_pipe_mem(piece->pipe) / tile,
                              .maxbuf = darktable.dtresources.singlebuffer / tile,
                              .align = 2, .overlap = 1 };
}

static void _host_tiles(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  _commit(pipe, 1.f, FALSE);
  float full[29 * 13 * 4];
  memcpy(full, _render(pipe, 1, 2, 29, 13, 1.f), sizeof(full));
  dt_dev_pixelpipe_cache_flush(pipe);
  const dt_halide_backend_t *const selected = darktable.compute_backend;
  darktable.compute_backend = dt_halide_backend(NULL);
  exposure->tiling_callback = _tile_limits;
  const int before = runs;
  const float *const tiled = _render(pipe, 1, 2, 29, 13, 1.f);
  exposure->tiling_callback = exposure->so->tiling_callback;
  darktable.compute_backend = selected;
  assert_true(runs - before > 1);
  assert_memory_equal(tiled, full, sizeof(full));
}

static void _transpose(dt_iop_module_t *self, dt_dev_pixelpipe_iop_t *piece,
                       const dt_iop_roi_t *out, dt_iop_roi_t *in)
{
  *in = (dt_iop_roi_t){ out->y, out->x, out->height, out->width, out->scale };
}

static void _transpose_tile(dt_iop_module_t *self, dt_dev_pixelpipe_iop_t *piece,
                            const void *input, void *output, const dt_iop_roi_t *in, const dt_iop_roi_t *out)
{
  runs++;
  assert_true(piece->pipe->tiling);
  assert_int_equal((out->x - piece->processed_roi_out.x) % 2, 0);
  assert_int_equal((out->y - piece->processed_roi_out.y) % 2, 0);
  assert_int_equal(piece->xtrans[0][0], 6 * (in->y % 6) + in->x % 6);
  if(interrupt)
  {
    piece->process_failed = TRUE;
    return;
  }

  // clamping on a tile boundary would give a seam without the overlap
  const uint16_t *const src = input;
  float *const dst = output;
  for(int y = 0; y < out->height; y++)
    for(int x = 0; x < out->width; x++)
      dst[y * out->width + x] = src[x * in->width + y]
        + src[MIN(x + 1, in->height - 1) * in->width + MIN(y + 1, in->width - 1)];
}

static void _tiled_window(void **state)
{
  enum { width = 31, height = 17 };
  dt_iop_module_t module = { .so = exposure->so, .flags = exposure->flags, .tiling_callback = _tile_limits,
                             .modify_roi_in = _transpose, .process = _transpose_tile };
  dt_dev_pixelpipe_iop_t piece = { .pipe = *state, .module = &module, .dsc_in.filters = 9,
    .plan.input_cst = IOP_CS_RAW, .plan.bpp = sizeof(float),
    .processed_roi_in = { 5, 3, height, width, 1.f }, .processed_roi_out = { 3, 5, width, height, 1.f } };
  uint16_t input[width * height] DT_ALIGNED_ARRAY;
  float output[width * height] DT_ALIGNED_ARRAY;
  for(int k = 0; k < width * height; k++) input[k] = k;
  for(int y = 0; y < 6; y++)
    for(int x = 0; x < 6; x++)
      piece.dsc_in.xtrans[y][x] = 6 * y + x;

  runs = 0;
  default_process_tiling(&module, &piece, input, output, &piece.processed_roi_in,
                         &piece.processed_roi_out, sizeof(*input));
  assert_true(runs > 1);
  assert_false(piece.pipe->tiling);
  assert_int_equal(piece.xtrans[0][0], 6 * 3 + 5);
  for(int y = 0; y < height; y++)
    for(int x = 0; x < width; x++)
      assert_float_equal(output[y * width + x], x * height + y
        + MIN(x + 1, width - 1) * height + MIN(y + 1, height - 1), 0.f);

  runs = 0;
  interrupt = TRUE;
  for(int k = 0; k < width * height; k++) output[k] = -1.f;
  default_process_tiling(&module, &piece, input, output, &piece.processed_roi_in,
                         &piece.processed_roi_out, sizeof(*input));
  interrupt = FALSE;
  assert_true(piece.process_failed);
  assert_false(piece.pipe->tiling);
  assert_int_equal(runs, 1);
  for(int k = 0; k < width * height; k++) assert_float_equal(output[k], -1.f, 0.f);
}

int main(int argc, char *argv[])
{
  const int init = dt_test_catalog_init(argc > 1 ? argv[1] : NULL);
  if(init) return init;
  const struct CMUnitTest tests[] = {
    cmocka_unit_test(_frame_storage),
    cmocka_unit_test(_windows),
    cmocka_unit_test(_cancellation),
    cmocka_unit_test(_undo),
    cmocka_unit_test(_blend_descriptor),
    cmocka_unit_test(_refresh),
    cmocka_unit_test(_incompatible),
    cmocka_unit_test(_source_grid),
    cmocka_unit_test(_source_format),
    cmocka_unit_test(_accepted_result),
    cmocka_unit_test(_host_tiles),
    cmocka_unit_test(_retained_inputs),
    cmocka_unit_test(_tiled_window)
  };
  const int rc = cmocka_run_group_tests(tests, _setup, _teardown);
  dt_test_catalog_teardown(NULL);
  return rc;
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
