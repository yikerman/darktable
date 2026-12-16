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
#include "common/film.h"
#include "common/mipmap_cache.h"
#include "common/opencl.h"
#include "develop/pixelpipe.h"

#ifdef _WIN32
#include "win/main_wrapper.h"
#endif

static dt_develop_t dev;
static dt_dev_pixelpipe_t pipe_data;
static dt_iop_module_t module;
static dt_dev_pixelpipe_iop_t piece;
static const dt_iop_roi_t roi = { .width = 32, .height = 32, .scale = 1.f };
static char *path;
static dt_filmid_t film_id;
static gboolean gpu;
static float input[32 * 32 * 4] DT_ALIGNED_ARRAY;

static int _setup(void **state)
{
  dt_iop_module_so_t *const so = dt_iop_get_module_so("overlay");
  assert_non_null(so);
  assert_false(dt_iop_load_module_by_so(&module, so, &dev));
  pipe_data.image.id = dt_test_catalog_image("mire1.cr2");
  pipe_data.image.width = pipe_data.image.height = 32;
  pipe_data.type = DT_DEV_PIXELPIPE_EXPORT;
  pipe_data.devid = gpu ? dt_opencl_lock_device(pipe_data.type) : DT_DEVICE_CPU;
  if(gpu) assert_true(pipe_data.devid > DT_DEVICE_CPU);
  pipe_data.nodes = g_list_append(NULL, &piece);
  piece = (dt_dev_pixelpipe_iop_t){ .module = &module, .pipe = &pipe_data, .colors = 4,
                                    .enabled = TRUE, .buf_in = roi };
  module.init_pipe(&module, &pipe_data, &piece);

  dt_film_t film;
  dt_film_init(&film);
  film_id = dt_film_new(&film, darktable.configdir);
  dt_film_cleanup(&film);
  path = g_build_filename(darktable.configdir, "source.png", NULL);
  return 0;
}

static void _source(const char *file, const int w, const int h, const float red, const float blue)
{
  cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w, h);
  cairo_t *cr = cairo_create(surface);
  cairo_set_source_rgb(cr, red, 0, blue);
  cairo_paint(cr);
  cairo_destroy(cr);
  assert_int_equal(cairo_surface_write_to_png(surface, file), CAIRO_STATUS_SUCCESS);
  cairo_surface_destroy(surface);
}

static int _teardown(void **state)
{
  g_free(path);
  module.cleanup_pipe(&module, &pipe_data, &piece);
  g_list_free(pipe_data.nodes);
  dt_iop_cleanup_module(&module);
  if(gpu) dt_opencl_unlock_device(pipe_data.devid);
  return 0;
}

static void _render(float *out)
{
#ifdef HAVE_OPENCL
  if(gpu)
  {
    const int devid = pipe_data.devid;
    cl_mem src = dt_opencl_copy_host_to_image(devid, input, 32, 32, 4 * sizeof(float));
    cl_mem dst = dt_opencl_alloc_device(devid, 32, 32, 4 * sizeof(float));
    assert_non_null(src);
    assert_non_null(dst);
    assert_int_equal(module.process_cl(&module, &piece, src, dst, &roi, &roi), CL_SUCCESS);
    assert_int_equal(dt_opencl_copy_image_to_host(devid, out, dst, 32, 32, 4 * sizeof(float)), CL_SUCCESS);
    dt_opencl_release_mem_object(src);
    dt_opencl_release_mem_object(dst);
    return;
  }
#endif
  module.process(&module, &piece, input, out, &roi, &roi);
  assert_false(piece.process_failed);
}

static void _check(const int mode)
{
  memcpy(module.params, module.default_params, module.params_size);
  dt_imgid_t *const id = module.get_p(module.params, "imgid");
  *id = INT_MAX;
  g_strlcpy(module.get_p(module.params, "filename"), path, 1024);
  *(int *)module.get_p(module.params, "compositing") = mode;
  module.commit_params(&module, module.params, &pipe_data, &piece);
  dt_dev_pixelpipe_plan(&pipe_data, &dev, NULL);
  const dt_hash_t missing = piece.plan.output;

  // importing a replacement must neither change the planned value nor edit the stored id
  _source(path, 64, 32, 1.f, 0.f);
  const dt_imgid_t source = dt_image_import(film_id, path, TRUE, FALSE);
  assert_true(dt_is_valid_imgid(source));
  float out[32 * 32 * 4] DT_ALIGNED_ARRAY;
  _render(out);
  assert_memory_equal(out, input, sizeof(out));
  dt_dev_pixelpipe_plan(&pipe_data, &dev, NULL);
  assert_int_not_equal(piece.plan.output, missing);
  assert_int_equal(*id, INT_MAX);
  const dt_dev_pixelpipe_plan_t original = piece.plan;
  float reference[32 * 32 * 4] DT_ALIGNED_ARRAY;
  _render(reference);
  assert_true(reference[(16 * 32 + 16) * 4] > 0.f);
  dt_dev_pixelpipe_plan(&pipe_data, &dev, NULL);
  assert_int_equal(piece.plan.output, original.output);

  // same id and dimensions, different pixels. only a new plan sees the change
  _source(path, 64, 32, 0.f, 1.f);
  dt_mipmap_cache_evict_at_size(source, DT_MIPMAP_FULL);
  _render(out);
  assert_memory_equal(out, reference, sizeof(out));
  dt_dev_pixelpipe_plan(&pipe_data, &dev, NULL);
  assert_int_equal(piece.plan.input, original.input);
  assert_int_not_equal(piece.plan.operation, original.operation);
  assert_int_not_equal(piece.plan.output, original.output);
  _render(reference);
  assert_true(reference[(16 * 32 + 3) * 4 + 2] > 0.f);

  // identical samples in a different rectangle change the placement
  const dt_hash_t landscape = piece.plan.output;
  _source(path, 32, 64, 0.f, 1.f);
  dt_mipmap_cache_evict_at_size(source, DT_MIPMAP_FULL);
  dt_dev_pixelpipe_plan(&pipe_data, &dev, NULL);
  assert_int_not_equal(piece.plan.output, landscape);
  _render(reference);
  assert_float_equal(reference[(16 * 32 + 3) * 4 + 2], 0.f, 0.f);
  assert_true(reference[(3 * 32 + 16) * 4 + 2] > 0.f);

  dt_image_remove(source);
  _render(out);
  assert_memory_equal(out, reference, sizeof(out));
  dt_dev_pixelpipe_plan(&pipe_data, &dev, NULL);
  assert_int_equal(piece.plan.output, missing);
  _render(out);
  assert_memory_equal(out, input, sizeof(out));
}

static void _float(void **state)
{
  _check(0);
}

static void _legacy(void **state)
{
  _check(1);
}

static void _link(const dt_imgid_t host, const dt_imgid_t source)
{
  dt_develop_t image;
  dt_dev_init(&image, FALSE);
  dt_dev_load_image(&image, host);
  dt_iop_module_t *const m = dt_iop_get_module_by_op_priority(image.iop, "overlay", 0);
  *(dt_imgid_t *)m->get_p(m->params, "imgid") = source;
  dt_dev_add_history_item_ext(&image, m, TRUE, TRUE);
  dt_dev_write_history(&image);
  dt_dev_cleanup(&image);
}

static void _nested(void **state)
{
  g_autofree char *other = g_build_filename(darktable.configdir, "other.png", NULL);
  _source(path, 64, 64, 1.f, 0.f);
  _source(other, 64, 64, 0.f, 1.f);
  const dt_imgid_t red = dt_image_import(film_id, path, TRUE, FALSE);
  const dt_imgid_t blue = dt_image_import(film_id, other, TRUE, FALSE);
  _link(red, blue);
  _link(blue, red);

  // the back edge in a cycle is omitted, leaving blue over red
  *(dt_imgid_t *)module.get_p(module.default_params, "imgid") = red;
  module.commit_params(&module, module.default_params, &pipe_data, &piece);
  float out[32 * 32 * 4] DT_ALIGNED_ARRAY;
  const int center = (16 * 32 + 16) * 4;
  dt_dev_pixelpipe_plan(&pipe_data, &dev, NULL);
  _render(out);
  assert_true(out[center + 2] > out[center]);

  // a direct self-overlay uses the host with its own overlays disabled
  pipe_data.image.id = red;
  dt_dev_pixelpipe_plan(&pipe_data, &dev, NULL);
  _render(out);
  assert_true(out[center] > out[center + 2]);
}

int main(int argc, char *argv[])
{
  gpu = argc > 1 && !strcmp(argv[1], "--opencl");
  if(dt_test_catalog_init(gpu)) return 1;
  const struct CMUnitTest tests[] = {
    cmocka_unit_test(_float), cmocka_unit_test(_legacy), cmocka_unit_test(_nested)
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
