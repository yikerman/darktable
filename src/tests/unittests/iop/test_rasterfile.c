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

#include "iop/rasterfile.c"

#ifdef _WIN32
#include "win/main_wrapper.h"
#endif

static dt_develop_t dev;
static dt_iop_module_so_t so = { .op = "rasterfile" };
static dt_iop_module_t module;
static dt_iop_rasterfile_params_t live;
static dt_rasterfile_cache_t cache;
static const dt_iop_roi_t roi = { .width = 2, .height = 2, .scale = 1.f };

typedef struct render_t
{
  dt_dev_pixelpipe_t pipe;
  dt_dev_pixelpipe_iop_t piece;
} render_t;

static render_t preview, export_render;
static gchar *folder, *file_a, *file_b;

static void _init_render(render_t *r, const dt_dev_pixelpipe_type_t type)
{
  memset(r, 0, sizeof(*r));
  r->pipe.image.id = 42;
  r->pipe.image.buf_dsc = (dt_iop_buffer_dsc_t){ .channels = 4, .datatype = TYPE_FLOAT, .cst = IOP_CS_RGB };
  r->pipe.type = type;
  r->pipe.store_all_raster_masks = TRUE;
  r->piece.pipe = &r->pipe;
  r->piece.module = &module;
  r->piece.enabled = TRUE;
  r->piece.buf_in = r->piece.buf_out = roi;
  r->piece.process_halide = process_halide;
  r->piece.raster_masks = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, (GDestroyNotify)dt_halide_free);
  r->pipe.nodes = g_list_append(NULL, &r->piece);
  init_pipe(&module, &r->pipe, &r->piece);
}

static void _write_mask(const char *path, const float value)
{
  const float pixels[] = { value, value, value, value };
  dt_write_pfm(path, 2, 2, pixels, sizeof(float));
}

static int _setup(void **state)
{
  darktable.num_openmp_threads = 1;
  folder = g_dir_make_tmp("dt-rasterfile-XXXXXX", NULL);
  assert_non_null(folder);
  file_a = g_build_filename(folder, "a.pfm", NULL);
  file_b = g_build_filename(folder, "b.pfm", NULL);
  _write_mask(file_a, .25f);
  _write_mask(file_b, .75f);

  memset(&cache, 0, sizeof(cache));
  dt_pthread_mutex_init(&cache.lock);
  live = (dt_iop_rasterfile_params_t){ .mode = DT_RASTERFILE_MODE_ALL };
  g_strlcpy(live.path, folder, sizeof(live.path));
  g_strlcpy(live.file, "a.pfm", sizeof(live.file));
  module = (dt_iop_module_t){ .so = &so, .dev = &dev, .params = &live, .params_size = sizeof(live),
                             .data = &cache, .distort_mask = distort_mask,
                             .output_format = default_output_format, .input_colorspace = default_colorspace, .output_colorspace = default_colorspace };
  _init_render(&preview, DT_DEV_PIXELPIPE_PREVIEW);
  _init_render(&export_render, DT_DEV_PIXELPIPE_EXPORT);
  return 0;
}

static int _teardown(void **state)
{
  cleanup_pipe(&module, &preview.pipe, &preview.piece);
  cleanup_pipe(&module, &export_render.pipe, &export_render.piece);
  g_hash_table_unref(preview.piece.raster_masks);
  g_hash_table_unref(export_render.piece.raster_masks);
  g_list_free(preview.pipe.nodes);
  g_list_free(export_render.pipe.nodes);
  g_clear_pointer(&cache.mask.pixels, g_bytes_unref);
  dt_pthread_mutex_destroy(&cache.lock);
  g_remove(file_a);
  g_remove(file_b);
  g_rmdir(folder);
  g_free(file_a);
  g_free(file_b);
  g_free(folder);
  return 0;
}

static dt_hash_t _plan(render_t *r, const char *filename)
{
  dt_iop_rasterfile_params_t params = live;
  g_strlcpy(params.file, filename, sizeof(params.file));
  commit_params(&module, (dt_iop_params_t *)&params, &r->pipe, &r->piece);
  r->piece.hash = dt_hash(DT_INITHASH, &params, sizeof(params));
  dt_dev_pixelpipe_plan(&r->pipe, &dev, NULL);
  return r->piece.plan.output;
}

static const float *_render(render_t *r, const float *input, float *output)
{
  dt_iop_process_halide_cpu(&module, &r->piece, input, output, &r->piece.processed_roi_in,
                            &r->piece.processed_roi_out);
  assert_false(r->piece.process_failed);
  dt_halide_buffer_t *const plane = g_hash_table_lookup(r->piece.raster_masks, GINT_TO_POINTER(BLEND_RASTER_ID));
  return plane ? dt_halide_host(plane) : NULL;
}

static const float *_mask(render_t *r)
{
  const float input[16] = { 0 };
  float output[16];
  return _render(r, input, output);
}

static void _expect_mask(render_t *r, const float expected)
{
  const float *const mask = _mask(r);
  assert_non_null(mask);
  for(int k = 0; k < 4; k++) assert_float_equal(mask[k], expected, 1e-6f);
}

static void _two_pipes(void **state)
{
  const dt_hash_t first = _plan(&preview, "a.pfm");
  _plan(&export_render, "b.pfm");
  _expect_mask(&export_render, .75f);
  _expect_mask(&preview, .25f);
  assert_int_equal(_plan(&preview, "a.pfm"), first);
  _expect_mask(&export_render, .75f);
}

static void _channels(void **state)
{
  const float pixels[12] = { .25f, .5f, .75f };
  dt_write_pfm(file_a, 2, 2, pixels, 3 * sizeof(float));
  dt_iop_rasterfile_params_t p = live;
  p.mode = DT_RASTERFILE_MODE_RED;
  commit_params(&module, (dt_iop_params_t *)&p, &preview.pipe, &preview.piece);
  dt_dev_pixelpipe_plan(&preview.pipe, &dev, NULL);
  p.mode = DT_RASTERFILE_MODE_GREEN;
  commit_params(&module, (dt_iop_params_t *)&p, &export_render.pipe, &export_render.piece);
  dt_dev_pixelpipe_plan(&export_render.pipe, &dev, NULL);
  const float *const red = _mask(&preview);
  const float *const green = _mask(&export_render);
  assert_non_null(red);
  assert_non_null(green);
  assert_float_equal(red[0], .25f, 1e-6f);
  assert_float_equal(green[0], .5f, 1e-6f);
}

static void _replacement(void **state)
{
  const dt_hash_t first = _plan(&preview, "a.pfm");
  const dt_hash_t prefix = preview.piece.plan.input;
  assert_int_equal(_plan(&export_render, "a.pfm"), first);
  assert_int_equal(g_rename(file_b, file_a), 0);
  dt_dev_pixelpipe_plan(&preview.pipe, &dev, NULL);
  assert_int_equal(preview.piece.plan.input, prefix);
  assert_int_not_equal(preview.piece.plan.output, first);
  _expect_mask(&preview, .75f);
  _expect_mask(&export_render, .25f);
  assert_int_equal(g_remove(file_a), 0);
  dt_dev_pixelpipe_plan(&preview.pipe, &dev, NULL);
  assert_null(_mask(&preview));
  _write_mask(file_a, .25f);
  dt_dev_pixelpipe_plan(&preview.pipe, &dev, NULL);
  assert_int_equal(preview.piece.plan.output, first);
  _expect_mask(&preview, .25f);
}

static void _window(void **state)
{
  const float ramp[] = { 0.f, 1.f, 0.f, 1.f };
  dt_write_pfm(file_a, 2, 2, ramp, sizeof(float));
  preview.piece.buf_in = (dt_iop_roi_t){ .width = 8, .height = 1, .scale = 1.f };
  preview.piece.buf_out = (dt_iop_roi_t){ .x = 1, .width = 2, .height = 1, .scale = 1.f };
  _plan(&preview, "a.pfm");
  const float input[32] = { [4] = -.5f, [5] = 2.f, [6] = 1.f, [7] = .625f };
  float output[8];
  const float *mask = _render(&preview, input, output);
  assert_non_null(mask);
  assert_float_equal(mask[0], .25f, 1e-6f);
  assert_float_equal(mask[1], .5f, 1e-6f);
  assert_memory_equal(output, input + 4, sizeof(output));

  preview.pipe.type = DT_DEV_PIXELPIPE_FULL;
  preview.pipe.view.focus = &module;
  preview.pipe.store_all_raster_masks = FALSE;
  _plan(&preview, "a.pfm");
  assert_null(_render(&preview, input, output));
  assert_int_equal(preview.pipe.mask_display, DT_DEV_PIXELPIPE_DISPLAY_PASSTHRU);
  for(int c = 0; c < 3; c++) assert_float_equal(output[c], .35f, 1e-6f);
  assert_float_equal(output[3], .625f, 0.f);
  assert_float_equal(output[4], .5f, 1e-6f);
}

static void _raw_display(void **state)
{
  preview.pipe.type = DT_DEV_PIXELPIPE_FULL;
  preview.pipe.view.focus = &module;
  preview.pipe.image.flags = DT_IMAGE_RAW;
  preview.pipe.image.buf_dsc = (dt_iop_buffer_dsc_t){ .channels = 1, .datatype = TYPE_FLOAT, .cst = IOP_CS_RAW };
  preview.piece.buf_in = (dt_iop_roi_t){ .width = 16, .height = 1, .scale = 1.f };
  preview.piece.buf_out = (dt_iop_roi_t){ .x = 6, .width = 2, .height = 1, .scale = 1.f };
  _plan(&preview, "missing.pfm");
  const float input[16] = { .16f };
  float output[2];
  assert_null(_render(&preview, input, output));
  // only one pair of radius-three taps can reach the impulse six samples away
  assert_float_equal(output[0], .2f * .4f / 7.f, 1e-6f);
  assert_float_equal(output[1], 0.f, 1e-6f);
}

int main(int argc, char *argv[])
{
  const struct CMUnitTest tests[] = {
    cmocka_unit_test_setup_teardown(_two_pipes, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_channels, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_replacement, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_window, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_raw_display, _setup, _teardown),
  };
  return cmocka_run_group_tests(tests, NULL, NULL);
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
