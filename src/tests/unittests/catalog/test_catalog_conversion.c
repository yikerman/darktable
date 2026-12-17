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
#include "common/mipmap_cache.h"
#include "common/opencl.h"
#include "develop/pixelpipe.h"
#include "halide/runtime.h"

#ifdef _WIN32
#include "win/main_wrapper.h"
#endif

static dt_develop_t dev;
static dt_develop_t *saved;
static dt_dev_pixelpipe_t pipe_data;
static dt_iop_module_t *exposure, *levels;
static float input[8 * 8 * 4] DT_ALIGNED_ARRAY;
static float original[8 * 8 * 4] DT_ALIGNED_ARRAY;
static float reference[8 * 8 * 4] DT_ALIGNED_ARRAY;
static gboolean gpu;
static int attempts;
static int resolutions;

static void _resolve(dt_dev_pixelpipe_iop_t *piece, const dt_iop_buffer_dsc_t *format)
{
  resolutions++;
  assert_int_equal(piece->processed_roi_in.width, 8);
  assert_int_equal(piece->processed_roi_in.height, 8);
  assert_int_equal(format->cst, IOP_CS_RGB);
}

static dt_iop_module_t *_add(const char *op, const int order)
{
  dt_iop_module_t *const m = calloc(1, sizeof(*m));
  assert_false(dt_iop_load_module_by_so(m, dt_iop_get_module_so(op), &dev));
  m->enabled = TRUE;
  m->iop_order = order;
  dev.iop = g_list_append(dev.iop, m);
  return m;
}

#ifdef HAVE_OPENCL
static int _fail_device(dt_iop_module_t *self, dt_dev_pixelpipe_iop_t *piece,
                 cl_mem in, cl_mem out, const dt_iop_roi_t *roi_in, const dt_iop_roi_t *roi_out)
{
  attempts++;
  piece->process_failed = TRUE;
  return DT_OPENCL_PROCESS_CL;
}

static int _lose_device(dt_iop_module_t *self, dt_dev_pixelpipe_iop_t *piece,
                        cl_mem in, cl_mem out, const dt_iop_roi_t *roi_in, const dt_iop_roi_t *roi_out)
{
  attempts++;
  piece->pipe->device_error = TRUE;
  piece->process_failed = TRUE;
  return CL_SUCCESS;
}
#endif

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
  exposure = _add("exposure", 100);
#ifdef HAVE_OPENCL
  if(gpu) exposure->process_cl = dt_test_gain_cl;
#endif
  levels = _add("levels", 200);
  for(int i = 0; i < 8 * 8 * 4; i++) original[i] = (i % 31 + 1) / 32.f;
  dt_dev_pixelpipe_t *const pipe = &pipe_data;
  assert_true(dt_dev_pixelpipe_init_export(pipe, 8, 8, IMAGEIO_FLOAT, FALSE));
  dt_dev_pixelpipe_set_input(pipe, &dev, input, 8, 8, 1.f);
  dt_test_catalog_create_nodes(pipe, &dev);
  dt_ioppr_set_pipe_work_profile_info(&dev, pipe, DT_COLORSPACE_LIN_REC2020, "", INTENT_RELATIVE_COLORIMETRIC);
  *state = pipe;
  return 0;
}

static int _teardown(void **state)
{
  dt_dev_pixelpipe_cleanup(&pipe_data);
  dt_dev_cleanup(&dev);
  darktable.develop = saved;
  return 0;
}

static void _run(dt_dev_pixelpipe_t *pipe, const gboolean prefix, const gboolean device)
{
  for(GList *n = pipe->nodes; n; n = n->next)
  {
    dt_dev_pixelpipe_iop_t *const piece = n->data;
    dt_iop_module_t *const m = piece->module;
    piece->enabled = prefix || m != exposure;
    dt_iop_commit_params(m, m->default_params, m->default_blendop_params, pipe, piece);
    if(!device) piece->process_cl_ready = FALSE;
  }
  dt_dev_pixelpipe_get_dimensions(pipe, &dev, 8, 8, &pipe->processed_width, &pipe->processed_height);
  assert_false(dt_dev_pixelpipe_process(pipe, &dev, 0, 0, 8, 8, 1.f, DT_DEVICE_NONE));
  dt_atomic_set_int(&pipe->shutdown, DT_DEV_PIXELPIPE_STOP_NO);
}

static void _source(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  memcpy(input, original, sizeof(input));
  _run(pipe, FALSE, FALSE);
  assert_memory_equal(input, original, sizeof(input));
  memcpy(reference, pipe->backbuf, sizeof(reference));
  _run(pipe, FALSE, FALSE);
  assert_memory_equal(reference, pipe->backbuf, sizeof(reference));
}

static void _source_windows(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  dt_dev_pixelpipe_iop_t *const first = pipe->nodes->data;
  dt_dev_pixelpipe_iop_t *const second = pipe->nodes->next->data;
  first->enabled = second->enabled = FALSE;
  memcpy(input, original, sizeof(input));
  // a crop extending past the top left keeps the origin of the requested window
  assert_false(dt_dev_pixelpipe_process(pipe, &dev, -1, -1, 3, 3, 1.f, DT_DEVICE_NONE));
  dt_atomic_set_int(&pipe->shutdown, DT_DEV_PIXELPIPE_STOP_NO);
  const float *const frame = pipe->backbuf;
  for(int y = 0; y < 3; y++)
    for(int x = 0; x < 3; x++)
      for_four_channels(c)
        assert_float_equal(frame[4*(3*y+x)+c], x && y ? input[4*(8*(y-1)+x-1)+c] : 0.f, 0.f);

  // scaling a window must sample the same grid as the complete image
  assert_false(dt_dev_pixelpipe_process(pipe, &dev, 0, 0, 5, 5, .65f, DT_DEVICE_NONE));
  dt_atomic_set_int(&pipe->shutdown, DT_DEV_PIXELPIPE_STOP_NO);
  memcpy(reference, pipe->backbuf, 5 * 5 * 4 * sizeof(float));
  assert_false(dt_dev_pixelpipe_process(pipe, &dev, 2, 1, 3, 2, .65f, DT_DEVICE_NONE));
  dt_atomic_set_int(&pipe->shutdown, DT_DEV_PIXELPIPE_STOP_NO);
  for(int y = 0; y < 2; y++)
    assert_memory_equal((const float *)pipe->backbuf + 4 * 3 * y,
                        reference + 4 * (5 * (y + 1) + 2), 4 * 3 * sizeof(float));

  // padding a scaled window past the top left keeps the same sampling grid
  assert_false(dt_dev_pixelpipe_process(pipe, &dev, -1, -1, 3, 3, .65f, DT_DEVICE_NONE));
  dt_atomic_set_int(&pipe->shutdown, DT_DEV_PIXELPIPE_STOP_NO);
  for(int y = 0; y < 2; y++)
    assert_memory_equal((const float *)pipe->backbuf + 4 * (3 * (y + 1) + 1),
                        reference + 4 * 5 * y, 4 * 2 * sizeof(float));

  first->enabled = TRUE;
  dt_iop_commit_params(exposure, exposure->default_params, exposure->default_blendop_params, pipe, first);
  dt_dev_pixelpipe_get_dimensions(pipe, &dev, 8, 8, &pipe->processed_width, &pipe->processed_height);
  assert_false(dt_dev_pixelpipe_process(pipe, &dev, 3, 2, 1, 1, 1.f, DT_DEVICE_NONE));
  dt_atomic_set_int(&pipe->shutdown, DT_DEV_PIXELPIPE_STOP_NO);
  assert_float_equal(((const float *)pipe->backbuf)[0], input[4*(8*2+3)], 1e-6f);

  for(size_t k = 0; k < G_N_ELEMENTS(input); k++) input[k] = .25f;
  dt_dev_pixelpipe_cache_cleanup(pipe);
  assert_true(dt_dev_pixelpipe_cache_init(pipe, DT_PIPECACHE_MIN, 0, 0));
  assert_false(dt_dev_pixelpipe_process(pipe, &dev, 0, 0, 4, 4, .5f, DT_DEVICE_NONE));
  dt_atomic_set_int(&pipe->shutdown, DT_DEV_PIXELPIPE_STOP_NO);
  assert_float_equal(((const float *)pipe->backbuf)[0], .25f, 1e-5f);
  // scaled input and operation can share the device. Only the sink needs a host slot
  const int slots = dt_halide_on_device(pipe->halide) ? 1 : 2;
  assert_int_equal(pipe->cache.allmem, slots * 4 * 4 * 4 * sizeof(float));
  second->enabled = TRUE;
}

static void _near_black(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  pipe->image.buf_dsc.cst = IOP_CS_LAB;
  dt_dev_pixelpipe_cache_flush(pipe);
  for(int k = 0; k < 64; k++)
  {
    input[4*k] = .5f;
    input[4*k+1] = .125f;
    input[4*k+2] = -.125f;
    input[4*k+3] = .75f;
  }
  _run(pipe, FALSE, gpu);
  pipe->image.buf_dsc.cst = IOP_CS_RGB;
  const float *const px = pipe->backbuf;
  assert_float_equal(px[1], px[0] * .25f, 1e-6f);
  assert_float_equal(px[3], .75f, 0.f);
}

static void _constant(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  int *const mode = levels->get_p(levels->default_params, "mode");
  float *const black = levels->get_p(levels->default_params, "black");
  *mode = 1;
  *black = 10.f;
  pipe->image.buf_dsc.cst = IOP_CS_LAB;
  dt_dev_pixelpipe_cache_flush(pipe);
  for(int k = 0; k < 64; k++) input[4*k] = 50.f;
  _run(pipe, FALSE, gpu);
  const float L = ((float *)pipe->backbuf)[0];
  *mode = 0;
  *black = 0.f;
  pipe->image.buf_dsc.cst = IOP_CS_RGB;
  assert_float_equal(L, 50.f, 1e-4f);
}

static void _whole_levels(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  dt_dev_pixelpipe_iop_t *const piece = pipe->nodes->next->data;
  int *const mode = levels->get_p(levels->default_params, "mode");
  *mode = 1;
  pipe->image.buf_dsc.cst = IOP_CS_LAB;
  dt_dev_pixelpipe_cache_flush(pipe);
  for(int k = 0; k < 64; k++)
  {
    input[4*k] = 10.f * (1 + k % 8);
    input[4*k+1] = input[4*k+2] = 0.f;
    input[4*k+3] = .75f;
  }
  _run(pipe, FALSE, gpu);
  const float whole = ((float *)pipe->backbuf)[0];
  const float right = ((float *)pipe->backbuf)[4 * 4];
  dt_iop_commit_params(levels, levels->default_params, levels->default_blendop_params, pipe, piece);
  assert_false(dt_dev_pixelpipe_process(pipe, &dev, 0, 0, 4, 8, 1.f, DT_DEVICE_NONE));
  dt_atomic_set_int(&pipe->shutdown, DT_DEV_PIXELPIPE_STOP_NO);
  const float left = ((float *)pipe->backbuf)[0];
  const int count = piece->histogram_stats.pixels;
  dt_iop_commit_params(levels, levels->default_params, levels->default_blendop_params, pipe, piece);
  assert_false(dt_dev_pixelpipe_process(pipe, &dev, 4, 0, 4, 8, 1.f, DT_DEVICE_NONE));
  dt_atomic_set_int(&pipe->shutdown, DT_DEV_PIXELPIPE_STOP_NO);
  const float shifted = ((float *)pipe->backbuf)[0];
  // two working buffers must not carry a previous export's distribution
  for(int k = 0; k < 64; k++) input[4*k] *= .5f;
  _run(pipe, FALSE, gpu);
  const float rescaled = ((float *)pipe->backbuf)[0];
  *mode = 0;
  pipe->image.buf_dsc.cst = IOP_CS_RGB;
  assert_float_equal(whole, 12.5f, .01f);
  assert_float_equal(left, whole, 1e-6f);
  assert_float_equal(shifted, right, 1e-6f);
  assert_int_equal(count, 64);
  assert_float_equal(rescaled, whole, .01f);
}

static void _retry(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  memcpy(input, original, sizeof(input));
  _run(pipe, TRUE, FALSE);
  memcpy(reference, pipe->backbuf, sizeof(reference));
  const float maximum = pipe->backbuf_dsc.processed_maximum[0];
#ifdef HAVE_OPENCL
  if(gpu)
  {
    __typeof__(exposure->process_cl) const convert = exposure->process_cl;
    exposure->process_cl = _fail_device;
    levels->process_cl = NULL;
    _run(pipe, TRUE, TRUE);
    assert_int_equal(attempts, 1);
    assert_float_equal(pipe->backbuf_dsc.processed_maximum[0], maximum, 0.f);
    assert_memory_equal(pipe->backbuf, reference, sizeof(reference));
    exposure->process_cl = convert;
    levels->process_cl = _fail_device;
  }
#endif
  _run(pipe, TRUE, gpu);
  assert_int_equal(attempts, gpu ? 2 : 0);
  assert_float_equal(pipe->backbuf_dsc.processed_maximum[0], maximum, 0.f);
  assert_memory_equal(input, original, sizeof(input));
  assert_memory_equal(pipe->backbuf, reference, sizeof(reference));
}

static void _plan_lifetime(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  dt_dev_pixelpipe_iop_t *const piece = pipe->nodes->next->data;
  memcpy(input, original, sizeof(input));
  _run(pipe, TRUE, FALSE);
  memcpy(reference, pipe->backbuf, sizeof(reference));
  piece->resolve = _resolve;
  attempts = resolutions = 0;
#ifdef HAVE_OPENCL
  levels->process_cl = _lose_device;
#endif
  _run(pipe, TRUE, gpu);
  assert_int_equal(attempts, gpu);
  assert_int_equal(resolutions, 1);
  assert_int_equal(pipe->plan_device, DT_DEVICE_CPU);
  assert_memory_equal(pipe->backbuf, reference, sizeof(reference));
  assert_memory_equal(input, original, sizeof(input));
#ifdef HAVE_OPENCL
  levels->process_cl = levels->so->process_cl;
#endif
  _run(pipe, TRUE, FALSE);
  assert_int_equal(resolutions, 2);
  piece->resolve = NULL;
}

static float _deflicker_gain(dt_dev_pixelpipe_t *pipe, const int crop_right)
{
  pipe->image.crop_right = crop_right;
  dt_dev_pixelpipe_cache_begin(pipe);
  dt_dev_pixelpipe_plan(pipe, &dev, NULL);
  const dt_dev_pixelpipe_iop_t *const piece = pipe->nodes->data;
  return piece->linear.scale;
}

static void _sensor_crop(void **state)
{
  dt_dev_pixelpipe_t *const pipe = dev.full.pipe;
  dt_mipmap_buffer_t buf;
  dt_mipmap_cache_get(&buf, dev.image_storage.id, DT_MIPMAP_FULL, DT_MIPMAP_BLOCKING, 'r');
  assert_non_null(buf.buf);
  // planning reads the raw mipmap independently of the pipe's input
  dt_dev_pixelpipe_set_input(pipe, &dev, NULL, buf.width, buf.height, 1.f);
  dt_mipmap_cache_release(&buf);
  pipe->image.width = pipe->iwidth;
  pipe->image.height = pipe->iheight;
  pipe->image.flags = DT_IMAGE_RAW;
  pipe->image.buf_dsc = (dt_iop_buffer_dsc_t){ .channels = 1, .datatype = TYPE_UINT16,
    .cst = IOP_CS_RAW, .rawprepare.raw_white_point = 16383 };
  dt_test_catalog_create_nodes(pipe, &dev);
  *(int *)exposure->get_p(exposure->default_params, "mode") = 1;
  *(float *)exposure->get_p(exposure->default_params, "deflicker_percentile") = 50.f;
  dt_iop_commit_params(exposure, exposure->default_params, exposure->default_blendop_params,
                       pipe, pipe->nodes->data);
  const int crop = pipe->iwidth * 3 / 4;
  const float whole = _deflicker_gain(pipe, 0);
  const float left = _deflicker_gain(pipe, crop);
  dt_dev_pixelpipe_cache_cleanup(pipe);
  assert_true(dt_dev_pixelpipe_cache_init(pipe, DT_PIPECACHE_MIN, 0, 8));
  assert_true(whole != left);
  assert_float_equal(whole, _deflicker_gain(pipe, 0), 0.f);
  assert_float_equal(left, _deflicker_gain(pipe, crop), 0.f);
}

static void _capture_estimate(void **state)
{
  enum { side = 64 };
  static float mosaic[side * side] DT_ALIGNED_ARRAY;
  for(int i = 0; i < side * side; i++) mosaic[i] = .15f + (i % 11) * .01f;
  dt_dev_pixelpipe_t *const pipe = dev.full.pipe;
  dt_dev_pixelpipe_cleanup_nodes(pipe);
  exposure->enabled = levels->enabled = FALSE;
  dt_iop_module_t *const demosaic = _add("demosaic", 10);
  demosaic->default_enabled = TRUE;
  dev.image_storage.width = dev.image_storage.p_width = side;
  dev.image_storage.height = dev.image_storage.p_height = side;
  dev.image_storage.exif_iso = 600;
  dev.image_storage.raw_white_point = 4096;
  dev.image_storage.flags = DT_IMAGE_RAW;
  dev.image_storage.buf_dsc = (dt_iop_buffer_dsc_t){
    .channels = 1, .datatype = TYPE_FLOAT, .cst = IOP_CS_RAW, .filters = 0x94949494u,
    .processed_maximum = { 1.f, 1.f, 1.f, 1.f }
  };
  dt_dev_pixelpipe_set_input(pipe, &dev, mosaic, side, side, 1.f);
  dt_test_catalog_create_nodes(pipe, &dev);
  dt_dev_pixelpipe_iop_t *const piece = dt_dev_distort_get_iop_pipe(&dev, pipe, demosaic);
  *(gboolean *)demosaic->get_p(demosaic->params, "cs_enabled") = TRUE;
  float *const radius = demosaic->get_p(demosaic->params, "cs_radius");
  *radius = 0.f;
  dt_iop_commit_params(demosaic, demosaic->params, demosaic->blend_params, pipe, piece);
  dt_dev_pixelpipe_get_dimensions(pipe, &dev, side, side, &pipe->processed_width, &pipe->processed_height);
  // a small sensor uses the default radius. Estimation must not rewrite its input
  dev.gui_attached = TRUE;
  for(int i = 0; i < 2; i++)
  {
    g_atomic_int_set(&pipe->status, DT_DEV_PIXELPIPE_RUNNING);
    assert_false(dt_dev_pixelpipe_process(pipe, &dev, 0, 0, side, side, 1.f, DT_DEVICE_NONE));
    dt_atomic_set_int(&pipe->shutdown, DT_DEV_PIXELPIPE_STOP_NO);
    float settings[2];
    assert_true(dt_dev_pixelpipe_read_result(demosaic, settings, sizeof(settings)));
    assert_float_equal(settings[0], .5f, 0.f);
    assert_float_equal(settings[1], .4f, 1e-6f);
    assert_float_equal(*radius, 0.f, 0.f);
    dt_dev_invalidate(&dev);
    assert_false(dt_dev_pixelpipe_read_result(demosaic, settings, sizeof(settings)));
  }
  dev.gui_attached = FALSE;
}

int main(int argc, char *argv[])
{
  gpu = argc > 1 && !strcmp(argv[1], "--opencl");
  if(dt_test_catalog_init(gpu)) return 1;
  const struct CMUnitTest tests[] = {
    cmocka_unit_test(_source),
    cmocka_unit_test(_source_windows),
    cmocka_unit_test(_near_black),
    cmocka_unit_test(_constant),
    cmocka_unit_test(_whole_levels),
    cmocka_unit_test(_retry),
    cmocka_unit_test(_plan_lifetime),
    cmocka_unit_test(_sensor_crop),
    cmocka_unit_test(_capture_estimate)
  };
  const int rc = gpu && !dt_opencl_running() ? 77 : cmocka_run_group_tests(tests, _setup, _teardown);
  dt_test_catalog_teardown(NULL);
  return rc;
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
