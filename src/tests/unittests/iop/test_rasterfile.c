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
  r->pipe.type = type;
  r->pipe.store_all_raster_masks = TRUE;
  r->piece.pipe = &r->pipe;
  r->piece.module = &module;
  r->piece.enabled = TRUE;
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

static void _expect_mask(render_t *r, const float expected)
{
  float *mask = _get_rasterfile_mask(&r->piece, &roi, &roi);
  assert_non_null(mask);
  for(int k = 0; k < 4; k++) assert_float_equal(mask[k], expected, 1e-6f);
  dt_free_align(mask);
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
  float *red = _get_rasterfile_mask(&preview.piece, &roi, &roi);
  float *green = _get_rasterfile_mask(&export_render.piece, &roi, &roi);
  assert_non_null(red);
  assert_non_null(green);
  assert_float_equal(red[0], .25f, 1e-6f);
  assert_float_equal(green[0], .5f, 1e-6f);
  dt_free_align(red);
  dt_free_align(green);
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
  assert_null(_get_rasterfile_mask(&preview.piece, &roi, &roi));
  _write_mask(file_a, .25f);
  dt_dev_pixelpipe_plan(&preview.pipe, &dev, NULL);
  assert_int_equal(preview.piece.plan.output, first);
  _expect_mask(&preview, .25f);
}

int main(int argc, char *argv[])
{
  const struct CMUnitTest tests[] = {
    cmocka_unit_test_setup_teardown(_two_pipes, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_channels, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_replacement, _setup, _teardown),
  };
  return cmocka_run_group_tests(tests, NULL, NULL);
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
