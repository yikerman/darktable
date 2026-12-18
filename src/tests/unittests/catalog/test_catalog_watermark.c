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
#include "common/metadata.h"
#include "develop/pixelpipe.h"

#ifdef _WIN32
#include "win/main_wrapper.h"
#endif

static gchar *dir;
static dt_develop_t dev;
static dt_dev_pixelpipe_t pipe_data;
static dt_iop_module_t module;
static dt_dev_pixelpipe_iop_t piece;
static const dt_iop_roi_t roi = { .width = 8, .height = 8, .scale = 1.f };

static void _render(float *out)
{
  const float in[8 * 8 * 4] DT_ALIGNED_ARRAY = { 0 };
  module.process(&module, &piece, in, out, &roi, &roi);
  assert_false(piece.process_failed);
}

static int _setup(void **state)
{
  if(dt_test_catalog_setup(state)) return -1;
  const dt_imgid_t id = dt_test_catalog_image("mire1.cr2");
  dt_iop_module_so_t *const so = dt_iop_get_module_so("watermark");
  assert_non_null(so);
  assert_false(dt_iop_load_module_by_so(&module, so, &dev));
  pipe_data.image.id = id;
  pipe_data.image.buf_dsc = (dt_iop_buffer_dsc_t){
    .channels = 4, .datatype = TYPE_FLOAT, .cst = IOP_CS_RGB
  };
  pipe_data.nodes = g_list_append(NULL, &piece);
  piece = (dt_dev_pixelpipe_iop_t){ .module = &module, .pipe = &pipe_data, .colors = 4,
                                    .enabled = TRUE, .buf_in = roi, .buf_out = roi,
                                    .process_halide = module.process_halide };
  module.init_pipe(&module, &pipe_data, &piece);
  dir = g_build_filename(darktable.configdir, "watermarks", NULL);
  assert_int_equal(g_mkdir_with_parents(dir, 0700), 0);
  return 0;
}

static int _teardown(void **state)
{
  g_free(dir);
  module.cleanup_pipe(&module, &pipe_data, &piece);
  g_list_free(pipe_data.nodes);
  dt_iop_cleanup_module(&module);
  return dt_test_catalog_teardown(state);
}

static void _svg(void **state)
{
  const dt_imgid_t id = pipe_data.image.id;
  module.commit_params(&module, module.default_params, &pipe_data, &piece);
  char *file = g_build_filename(dir, "darktable.svg", NULL);
  const char *svg = "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"8\" height=\"8\">"
                    "<rect width=\"8\" height=\"8\" fill=\"$(Xmp.dc.title)\"/></svg>";
  assert_true(g_file_set_contents(file, svg, -1, NULL));
  dt_metadata_set(id, "Xmp.dc.title", "red", FALSE);
  dt_dev_pixelpipe_plan(&pipe_data, &dev, NULL);
  const dt_dev_pixelpipe_plan_t red = piece.plan;

  // changing a dependency between planning and processing must leave the
  // already planned result intact, including a retry
  dt_metadata_set(id, "Xmp.dc.title", "blue", FALSE);
  float out[8 * 8 * 4] DT_ALIGNED_ARRAY;
  _render(out);
  assert_float_equal(out[0], 1.f, 1e-6f);
  assert_float_equal(out[2], 0.f, 1e-6f);
  dt_dev_pixelpipe_plan(&pipe_data, &dev, NULL);
  assert_int_equal(piece.plan.input, red.input);
  assert_int_not_equal(piece.plan.output, red.output);
  assert_int_not_equal(piece.plan.operation, red.operation);

  const dt_hash_t blue = piece.plan.output;
  _render(out);
  assert_float_equal(out[2], 1.f, 1e-6f);
  dt_metadata_set(id, "Xmp.dc.description", "unused", FALSE);
  dt_dev_pixelpipe_plan(&pipe_data, &dev, NULL);
  assert_int_equal(piece.plan.output, blue);
  memcpy(module.params, module.default_params, module.params_size);
  *(float *)module.get_p(module.params, "opacity") = 50.f;
  module.commit_params(&module, module.params, &pipe_data, &piece);
  dt_dev_pixelpipe_plan(&pipe_data, &dev, NULL);
  _render(out);
  assert_float_equal(out[2], .5f, 1e-6f);

  *(float *)module.get_p(module.params, "xoffset") = .5f;
  module.commit_params(&module, module.params, &pipe_data, &piece);
  dt_dev_pixelpipe_plan(&pipe_data, &dev, NULL);
  _render(out);
  assert_float_equal(out[2], 0.f, 1e-6f);
  assert_float_equal(out[4 * 4 + 2], .5f, 1e-6f);
  module.commit_params(&module, module.default_params, &pipe_data, &piece);
  dt_dev_pixelpipe_plan(&pipe_data, &dev, NULL);
  const char *empty = "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"8\" height=\"8\"/>";
  assert_true(g_file_set_contents(file, empty, -1, NULL));
  piece.release_device(&piece);
  _render(out);
  assert_float_equal(out[2], 1.f, 1e-6f);
  dt_dev_pixelpipe_plan(&pipe_data, &dev, NULL);
  assert_int_not_equal(piece.plan.output, blue);
  _render(out);
  assert_float_equal(out[2], 0.f, 1e-6f);

  g_free(file);
}

static void _png(void **state)
{
  char *filename = module.get_p(module.default_params, "filename");
  g_strlcpy(filename, "test.png", DT_MAX_FILENAME_LEN);
  *(float *)module.get_p(module.default_params, "opacity") = 50.f;
  module.commit_params(&module, module.default_params, &pipe_data, &piece);

  char *file = g_build_filename(dir, filename, NULL);
  cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 8, 8);
  cairo_t *cr = cairo_create(surface);
  cairo_set_source_rgb(cr, 0, 1, 0);
  cairo_paint(cr);
  cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
  cairo_set_source_rgba(cr, 1, 0, 0, 2. / 3.);
  cairo_rectangle(cr, 6, 3, 1, 1);
  cairo_fill(cr);
  cairo_destroy(cr);
  assert_int_equal(cairo_surface_write_to_png(surface, file), CAIRO_STATUS_SUCCESS);
  cairo_surface_destroy(surface);

  dt_dev_pixelpipe_plan(&pipe_data, &dev, NULL);
  const dt_hash_t key = piece.plan.output;
  assert_int_equal(g_remove(file), 0);
  g_free(file);
  float out[8 * 8 * 4] DT_ALIGNED_ARRAY;
  _render(out);
  assert_float_equal(out[1], .5f, 1e-6f);

  // the red pixel covers two thirds of the window at half opacity
  const dt_iop_roi_t window = { 6, 3, 1, 1, 1.f };
  const dt_aligned_pixel_t in = { .25f, 2.f, -.75f, .375f };
  module.process(&module, &piece, in, out, &window, &window);
  assert_false(piece.process_failed);
  assert_float_equal(out[0], .5f, 1e-6f);
  assert_float_equal(out[1], 4.f / 3.f, 1e-6f);
  assert_float_equal(out[2], -.5f, 1e-6f);
  assert_float_equal(out[3], in[3], 0.f);

  const dt_iop_roi_t adjacent = { 5, 3, 1, 1, 1.f };
  module.process(&module, &piece, in, out, &adjacent, &adjacent);
  assert_false(piece.process_failed);
  assert_float_equal(out[0], .125f, 1e-6f);
  assert_float_equal(out[1], 1.5f, 1e-6f);
  assert_float_equal(out[2], -.375f, 1e-6f);
  assert_float_equal(out[3], in[3], 0.f);

  dt_dev_pixelpipe_plan(&pipe_data, &dev, NULL);
  assert_int_not_equal(piece.plan.output, key);
  module.process(&module, &piece, in, out, &window, &window);
  assert_false(piece.process_failed);
  assert_memory_equal(out, in, sizeof(in));
}

int main(int argc, char *argv[])
{
  const struct CMUnitTest tests[] = { cmocka_unit_test(_svg), cmocka_unit_test(_png) };
  return cmocka_run_group_tests(tests, _setup, _teardown);
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
