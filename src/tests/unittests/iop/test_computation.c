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

#include "iop/exposure.c"
#include "libs/lib.h"

#ifdef _WIN32
#include "win/main_wrapper.h"
#endif

static dt_develop_t dev;
static dt_dev_pixelpipe_t pipe_data;
static dt_iop_module_so_t so = { .op = "exposure" };
static dt_iop_module_t module;
static dt_dev_pixelpipe_iop_t piece;
static dt_iop_exposure_params_t params;
static const dt_iop_roi_t roi = { .width = 1, .height = 1, .scale = 1.f };

static int _setup(void **state)
{
  darktable.num_openmp_threads = 1;
  dt_dev_pixelpipe_t *const pipe = &pipe_data;
  memset(pipe, 0, sizeof(*pipe));
  dt_pthread_mutex_init(&pipe->mutex);
  dt_pthread_mutex_init(&pipe->busy_mutex);
  dev.preview_pipe = pipe;
  dev.image_storage.id = 42;
  pipe->image = dev.image_storage;
  pipe->type = DT_DEV_PIXELPIPE_PREVIEW;
  pipe->halide = dt_halide_backend(NULL);
  params = (dt_iop_exposure_params_t){ .exposure = 1.f };
  module = (dt_iop_module_t){ .so = &so, .dev = &dev, .params = &params,
                              .output_format = output_format, .input_colorspace = default_colorspace, .output_colorspace = default_colorspace };
  piece = (dt_dev_pixelpipe_iop_t){ .module = &module, .pipe = pipe, .enabled = TRUE,
                                    .colors = 4, .hash = 42, .process_halide = process_halide };
  init_pipe(&module, pipe, &piece);
  pipe->nodes = g_list_append(NULL, &piece);
  assert_true(dt_dev_pixelpipe_cache_init(pipe, DT_PIPECACHE_MIN + 1));
  *state = pipe;
  return 0;
}

static int _teardown(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  dt_dev_pixelpipe_cache_cleanup(pipe);
  g_list_free(pipe->nodes);
  cleanup_pipe(&module, pipe, &piece);
  dt_pthread_mutex_destroy(&pipe->busy_mutex);
  dt_pthread_mutex_destroy(&pipe->mutex);
  return 0;
}

static void _retry(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  commit_params(&module, (dt_iop_params_t *)&params, pipe, &piece);
  dt_dev_pixelpipe_plan(pipe, &dev, NULL);
  const dt_iop_buffer_dsc_t input = { .channels = 4, .datatype = TYPE_FLOAT, .cst = IOP_CS_RGB,
                                      .processed_maximum = { 1.f, 2.f, 4.f, 1.f } };
  piece.dsc_in = piece.plan.format = input;
  output_format(&module, pipe, &piece, &piece.plan.format);
  const float in[4] DT_ALIGNED_ARRAY = { -.5f, .25f, 1.5f, 1.f };
  float out[4] DT_ALIGNED_ARRAY;
  const float expected[] = { -1.f, .5f, 3.f, 2.f };
  const float maximum[] = { 2.f, 4.f, 8.f, 1.f };
  params.exposure = 3.f;
  for(int attempt = 0; attempt < 2; attempt++)
  {
    dt_iop_process_halide_cpu(&module, &piece, in, out, &roi, &roi);
    assert_memory_equal(out, expected, sizeof(expected));
    assert_memory_equal(piece.plan.format.processed_maximum, maximum, sizeof(maximum));
  }
  const dt_hash_t key = dt_dev_pixelpipe_piece_hash(&piece, &roi, TRUE);
  commit_params(&module, (dt_iop_params_t *)&params, pipe, &piece);
  dt_dev_pixelpipe_plan(pipe, &dev, NULL);
  assert_int_not_equal(dt_dev_pixelpipe_piece_hash(&piece, &roi, TRUE), key);
}

static void _prefix(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  commit_params(&module, (dt_iop_params_t *)&params, pipe, &piece);
  piece.enabled = FALSE;
  dt_dev_pixelpipe_plan(pipe, &dev, NULL);
  const dt_hash_t source = piece.plan.output;
  module.enabled = TRUE;
  dt_dev_pixelpipe_plan(pipe, &dev, NULL);
  assert_int_equal(piece.plan.output, source);
  piece.enabled = TRUE;
  dt_dev_pixelpipe_plan(pipe, &dev, NULL);
  assert_int_equal(piece.plan.input, source);
  assert_int_not_equal(piece.plan.output, source);
  const dt_hash_t key = dt_dev_pixelpipe_piece_hash(&piece, &roi, TRUE);
  dt_iop_roi_t moved = roi;
  moved.x++;
  assert_int_not_equal(key, dt_dev_pixelpipe_piece_hash(&piece, &moved, TRUE));
  assert_int_equal(dt_dev_pixelpipe_piece_hash(&piece, NULL, TRUE), piece.plan.output);

  const dt_hash_t operation = piece.plan.operation;
  piece.hash++;
  dt_dev_pixelpipe_plan(pipe, &dev, NULL);
  assert_int_not_equal(piece.plan.operation, operation);
  assert_int_equal(piece.plan.output, piece.plan.operation);
  assert_int_not_equal(key, dt_dev_pixelpipe_piece_hash(&piece, &roi, TRUE));
}

static int _tags(void)
{
  return 0;
}

static void _observations(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  dt_iop_module_so_t gamma = { .op = "gamma" };
  dt_iop_module_t sink = { .dev = &dev, .so = &gamma, .flags = flags, .operation_tags = _tags,
                           .output_format = default_output_format,
                           .input_colorspace = default_colorspace, .output_colorspace = default_colorspace };
  dt_dev_pixelpipe_iop_t end = { .module = &sink, .pipe = pipe, .enabled = TRUE, .hash = 50 };
  dt_dev_pixelpipe_iop_t skipped = { .module = &module, .pipe = pipe };
  pipe->nodes = g_list_append(pipe->nodes, &skipped);
  pipe->nodes = g_list_append(pipe->nodes, &end);
  commit_params(&module, (dt_iop_params_t *)&params, pipe, &piece);
  assert_ptr_equal(dt_dev_pixelpipe_plan(pipe, &dev, NULL), &end);
  assert_ptr_equal(end.plan.previous, &piece);
  assert_ptr_equal(piece.plan.next, &end);
  assert_null(end.plan.next);
  assert_null(piece.plan.previous);
  assert_int_equal(end.plan.input, piece.plan.output);
  assert_false(end.plan.picker);
  assert_false(piece.plan.picker);
  const dt_hash_t key = end.plan.output;

  dev.gui_attached = TRUE;
  dt_dev_pixelpipe_plan(pipe, &dev, &module);
  assert_true(piece.plan.picker);
  assert_int_equal(end.plan.output, key);
  piece.histogram_bins = 256;
  dt_dev_pixelpipe_plan(pipe, &dev, NULL);
  assert_false(piece.plan.preview_histogram);
  assert_false(piece.plan.picker);
  assert_int_equal(end.plan.output, key);
  dev.gui_attached = FALSE;
  pipe->type = DT_DEV_PIXELPIPE_EXPORT;
  dt_dev_pixelpipe_plan(pipe, &dev, NULL);
  assert_false(piece.plan.preview_histogram);
  assert_false(end.plan.picker);
}

static void _compensation(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  params.compensate_exposure_bias = TRUE;
  params.compensate_hilite_pres = TRUE;
  pipe->image.exif_exposure_bias = 2.f;
  pipe->image.exif_highlight_preservation = 1.f;
  commit_params(&module, (dt_iop_params_t *)&params, pipe, &piece);
  dt_dev_pixelpipe_plan(pipe, &dev, NULL);
  assert_float_equal(piece.linear.scale, 1.f, 1e-6f);
  const dt_hash_t before = piece.plan.output;
  const dt_hash_t preblend = piece.plan.operation;
  pipe->image.exif_exposure_bias = 1.f;
  commit_params(&module, (dt_iop_params_t *)&params, pipe, &piece);
  dt_dev_pixelpipe_plan(pipe, &dev, NULL);
  assert_float_equal(piece.linear.scale, 2.f, 1e-6f);
  assert_int_not_equal(before, piece.plan.output);
  assert_int_not_equal(preblend, piece.plan.operation);
}

static void _device_identity(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  commit_params(&module, (dt_iop_params_t *)&params, pipe, &piece);
  dt_dev_pixelpipe_plan(pipe, &dev, NULL);
  const dt_hash_t semantic = dt_dev_pixelpipe_piece_hash(&piece, NULL, TRUE);
  const dt_hash_t cpu = dt_dev_pixelpipe_piece_hash(&piece, &roi, TRUE);
#define DEVICE_NAME(target, api) #target,
  const char *const devices[] = { DT_HALIDE_DEVICES(DEVICE_NAME) };
#undef DEVICE_NAME
  dt_hash_t keys[G_N_ELEMENTS(devices)];
  const dt_halide_backend_t *const selected = darktable.compute_backend;
  for(size_t i = 0; i < G_N_ELEMENTS(devices); i++)
  {
    pipe->halide = darktable.compute_backend = dt_halide_backend(devices[i]);
    assert_non_null(pipe->halide);
    assert_true(dt_halide_on_device(pipe->halide));
    dt_dev_pixelpipe_plan(pipe, &dev, NULL);
    keys[i] = dt_dev_pixelpipe_piece_hash(&piece, &roi, TRUE);
    assert_int_equal(semantic, dt_dev_pixelpipe_piece_hash(&piece, NULL, TRUE));
    assert_int_not_equal(cpu, keys[i]);
    for(size_t j = 0; j < i; j++) assert_int_not_equal(keys[j], keys[i]);

    // the next render's preference must leave the completed preview's key unchanged
    darktable.compute_backend = dt_halide_backend(NULL);
    assert_int_equal(keys[i], dt_dev_pixelpipe_piece_hash(&piece, &roi, TRUE));
  }
  pipe->halide = dt_halide_backend(NULL);
  darktable.compute_backend = selected;
  dt_dev_pixelpipe_plan(pipe, &dev, NULL);
  assert_int_equal(cpu, dt_dev_pixelpipe_piece_hash(&piece, &roi, TRUE));
}

static const dt_iop_buffer_dsc_t rgb = { .channels = 4, .datatype = TYPE_FLOAT, .cst = IOP_CS_RGB };

static void *_reserve(dt_dev_pixelpipe_t *pipe, const dt_hash_t key, const size_t size,
                      const dt_iop_buffer_dsc_t *format)
{
  const dt_iop_roi_t area = { .width = size / (4 * sizeof(float)), .height = 1, .scale = 1.f };
  dt_halide_buffer_t *const pixels = dt_dev_pixelpipe_cache_reserve(pipe, &piece, key, &area, format);
  assert_non_null(pixels);
  return dt_halide_host(pixels);
}

static void _publication(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  const size_t size = 4 * sizeof(float);
  dt_iop_buffer_dsc_t format = rgb;
  format.processed_maximum[0] = 2.f;
  float *const data = _reserve(pipe, 7, size, &format);
  assert_false(dt_dev_pixelpipe_cache_available(pipe, 7, size));
  data[0] = .25f;
  pipe->backbuf_hash = 7;
  dt_dev_pixelpipe_cache_finish(pipe, TRUE);
  assert_true(dt_dev_pixelpipe_cache_available(pipe, 7, size));

  _reserve(pipe, 8, size, &rgb);
  dt_dev_pixelpipe_cache_finish(pipe, FALSE);
  assert_false(dt_dev_pixelpipe_cache_available(pipe, 8, size));
  dt_halide_buffer_t *const held = dt_halide_ref(dt_dev_pixelpipe_cache_read(pipe, 7, size, &format));
  assert_float_equal(format.processed_maximum[0], 2.f, 0.f);

  // another live reader keeps its own value even as the working slots rotate
  _reserve(pipe, 9, size, &rgb);
  float *const replacement = _reserve(pipe, 10, size, &rgb);
  replacement[0] = .5f;
  assert_float_equal(((float *)dt_halide_host(held))[0], .25f, 0.f);
  dt_halide_free(held);
}

static void _working_buffers(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  const size_t size = 4 * 4 * 4 * sizeof(float);
  dt_iop_buffer_dsc_t format = rgb;
  dt_dev_pixelpipe_cache_begin(pipe);
  pipe->cache.retain[DT_PIPECACHE_EDIT] = 1;
  float *const retained = _reserve(pipe, 1, size, &format);
  retained[0] = .25f;
  void *const a = _reserve(pipe, 2, size, &format);
  void *const b = _reserve(pipe, 3, size, &format);
  assert_ptr_not_equal(a, b);
  assert_ptr_equal(_reserve(pipe, 4, size, &format), a);
  pipe->backbuf_hash = 4;
  dt_dev_pixelpipe_cache_finish(pipe, TRUE);
  assert_false(dt_dev_pixelpipe_cache_available(pipe, 2, size));
  assert_false(dt_dev_pixelpipe_cache_available(pipe, 3, size));
  assert_int_equal(pipe->cache.allmem, 2 * size);
  assert_true(dt_dev_pixelpipe_cache_available(pipe, 4, size));

  // moving focus cannot overwrite the current input, even on cancellation
  dt_dev_pixelpipe_cache_begin(pipe);
  pipe->cache.retain[DT_PIPECACHE_EDIT] = 5;
  assert_ptr_equal(dt_halide_host(dt_dev_pixelpipe_cache_read(pipe, 1, size, &format)), retained);
  float *const result = _reserve(pipe, 5, size, &format);
  assert_ptr_not_equal(retained, result);
  result[0] = .5f;
  dt_dev_pixelpipe_cache_finish(pipe, FALSE);
  assert_float_equal(retained[0], .25f, 0.f);
  assert_false(dt_dev_pixelpipe_cache_available(pipe, 5, size));
}

static void _delivery_as_input(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  const size_t size = 4 * sizeof(float);
  dt_iop_buffer_dsc_t format = rgb;
  dt_dev_pixelpipe_cache_begin(pipe);
  pipe->cache.retain[DT_PIPECACHE_EDIT] = 1;
  _reserve(pipe, 1, size, &format);
  void *const a = _reserve(pipe, 4, size, &format);
  pipe->backbuf_hash = 4;
  dt_dev_pixelpipe_cache_finish(pipe, TRUE);

  // adding steps can turn the previous delivery into the new edit input
  dt_dev_pixelpipe_cache_begin(pipe);
  pipe->cache.retain[DT_PIPECACHE_EDIT] = 4;
  dt_halide_buffer_t *const delivery = dt_dev_pixelpipe_cache_read(pipe, 4, size, &format);
  assert_non_null(delivery);
  assert_ptr_equal(dt_halide_host(delivery), a);
  for(int k = 6; k <= 9; k++)
    assert_ptr_not_equal(_reserve(pipe, k, size, &format), a);
  pipe->backbuf_hash = 9;
  dt_dev_pixelpipe_cache_finish(pipe, TRUE);
  assert_true(dt_dev_pixelpipe_cache_available(pipe, 4, size));
  assert_false(dt_dev_pixelpipe_cache_available(pipe, 1, size));
  assert_int_equal(pipe->cache.allmem, 2 * size);

  dt_dev_pixelpipe_cache_begin(pipe);
  assert_non_null(dt_dev_pixelpipe_cache_read(pipe, 9, size, &format));
  dt_dev_pixelpipe_cache_finish(pipe, TRUE);
  assert_int_equal(pipe->cache.allmem, size);
}

static void _flush_storage(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  for(int entries = DT_PIPECACHE_MIN; entries <= DT_PIPECACHE_MIN + 1; entries++)
  {
    dt_dev_pixelpipe_cache_cleanup(pipe);
    assert_true(dt_dev_pixelpipe_cache_init(pipe, entries));
    dt_dev_pixelpipe_cache_begin(pipe);
    for(int k = 1; k <= 4; k++)
      _reserve(pipe, k, 64, &rgb);
    pipe->backbuf_hash = 4;
    dt_dev_pixelpipe_cache_finish(pipe, TRUE);
    assert_int_equal(pipe->cache.allmem, pipe->nocache ? 0 : 64);
    dt_dev_pixelpipe_cache_flush(pipe);
    assert_int_equal(pipe->cache.allmem, 0);
  }
}

static void _pending_refresh(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  const size_t size = 4 * sizeof(float);
  dt_dev_pixelpipe_cache_begin(pipe);
  pipe->cache.retain[DT_PIPECACHE_EDIT] = 7;
  piece.iop_order = 100;
  _reserve(pipe, 7, size, &rgb);
  dt_dev_pixelpipe_cache_request(pipe, 200);
  piece.iop_order = 200;
  _reserve(pipe, 8, size, &rgb);
  dt_dev_pixelpipe_cache_request(pipe, 300);
  pipe->backbuf_hash = 8;
  dt_dev_pixelpipe_cache_finish(pipe, TRUE);
  assert_true(dt_dev_pixelpipe_cache_available(pipe, 8, size));

  dt_dev_pixelpipe_cache_begin(pipe);
  assert_true(dt_dev_pixelpipe_cache_available(pipe, 7, size));
  assert_false(dt_dev_pixelpipe_cache_available(pipe, 8, size));
}

static void _exact_region(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  dt_iop_buffer_dsc_t format = rgb;
  const dt_iop_roi_t full = { 0, 0, 4, 4, 1.f };
  const dt_iop_roi_t moved = { 1, 1, 4, 4, 1.f };
  const size_t size = 4 * 4 * 4 * sizeof(float);
  const dt_hash_t key = dt_dev_pixelpipe_piece_hash(&piece, &full, TRUE);
  const dt_hash_t other = dt_dev_pixelpipe_piece_hash(&piece, &moved, TRUE);
  void *const pixels = _reserve(pipe, key, size, &format);
  pipe->backbuf_hash = key;
  dt_dev_pixelpipe_cache_finish(pipe, TRUE);
  assert_null(dt_dev_pixelpipe_cache_read(pipe, other, size, &format));
  assert_null(dt_dev_pixelpipe_cache_read(pipe, key, size / 4, &format));
  assert_ptr_equal(dt_halide_host(dt_dev_pixelpipe_cache_read(pipe, key, size, &format)), pixels);
  dt_dev_pixelpipe_cache_flush(pipe);
  assert_null(dt_dev_pixelpipe_cache_read(pipe, key, size, &format));
}

static void _deflicker(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  dt_preview_data_t correction;
  dt_preview_data_alloc(&correction, &module);
  pipe->image.flags = DT_IMAGE_RAW;
  pipe->image.buf_dsc.channels = 1;
  pipe->image.buf_dsc.datatype = TYPE_UINT16;
  pipe->image.buf_dsc.rawprepare.raw_white_point = 16;
  params.mode = EXPOSURE_MODE_DEFLICKER;
  params.deflicker_percentile = 50.f;
  params.deflicker_target_level = -1.f;
  dt_iop_exposure_data_t *const d = piece.data;
  d->deflicker_imgid = pipe->image.id;
  d->deflicker_histogram = dt_calloc_align_type(uint32_t, 17);
  d->deflicker_histogram[2] = d->deflicker_histogram[8] = 1;
  d->deflicker_histogram_stats.pixels = 2;
  d->deflicker_histogram_stats.bins_count = 17;
  commit_params(&module, (dt_iop_params_t *)&params, pipe, &piece);
  dt_dev_pixelpipe_plan(pipe, &dev, NULL);
  assert_false(piece.linear.valid);
  assert_float_equal(piece.linear.scale, 4.f, 1e-6f);
  assert_non_null(piece.plan.info);
  assert_null(_preview_correction(&module));
  assert_float_equal(_exposure_proxy_get_effective_exposure(&module), 0.f, 0.f);

  // an accepted plan can supply the result even if a cache hit skips process()
  dt_preview_data_apply(&correction, &(dt_dev_readout_t){ .value = piece.plan.info });
  assert_float_equal(_exposure_proxy_get_effective_exposure(&module), 2.f, 1e-6f);
  params.deflicker_percentile = 75.f;
  assert_null(_preview_correction(&module));
  commit_params(&module, (dt_iop_params_t *)&params, pipe, &piece);
  dt_dev_pixelpipe_plan(pipe, &dev, NULL);
  dt_dev_pixelpipe_cache_finish(pipe, FALSE);
  assert_null(_preview_correction(&module));
  // a discarded plan cannot replace or free the previously accepted value
  params.deflicker_percentile = 50.f;
  assert_float_equal(_exposure_proxy_get_effective_exposure(&module), 2.f, 1e-6f);
  params.deflicker_percentile = 75.f;
  dt_dev_pixelpipe_plan(pipe, &dev, NULL);
  dt_preview_data_apply(&correction, &(dt_dev_readout_t){ .value = piece.plan.info });
  assert_non_null(_preview_correction(&module));
  assert_float_equal(_preview_correction(&module)->ev, 0.f, 1e-6f);
  assert_float_equal(piece.linear.scale, 1.f, 1e-6f);
  dev.image_storage.id++;
  assert_null(_preview_correction(&module));
  dt_preview_data_invalidate(&correction);
  assert_null(correction.value);
  dt_preview_data_free(&correction);
  assert_null(module.preview_data);
  assert_float_equal(_exposure_proxy_get_effective_exposure(&module), 0.f, 0.f);
  params.mode = EXPOSURE_MODE_MANUAL;
  commit_params(&module, (dt_iop_params_t *)&params, pipe, &piece);
  dt_dev_pixelpipe_plan(pipe, &dev, NULL);
  assert_null(piece.plan.info);
  assert_float_equal(_exposure_proxy_get_effective_exposure(&module), params.exposure, 0.f);
}

int main(int argc, char *argv[])
{
  const struct CMUnitTest tests[] = {
    cmocka_unit_test_setup_teardown(_retry, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_prefix, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_observations, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_compensation, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_device_identity, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_publication, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_working_buffers, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_delivery_as_input, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_flush_storage, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_pending_refresh, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_exact_region, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_deflicker, _setup, _teardown)
  };
  return cmocka_run_group_tests(tests, NULL, NULL);
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
