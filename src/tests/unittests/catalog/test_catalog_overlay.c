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
#include "develop/pixelpipe.h"
#include "halide/kernels.h"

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
static float input[32 * 32 * 4] DT_ALIGNED_ARRAY;

static int _setup(void **state)
{
  dt_iop_module_so_t *const so = dt_iop_get_module_so("overlay");
  assert_non_null(so);
  assert_false(dt_iop_load_module_by_so(&module, so, &dev));
  pipe_data.image.id = dt_test_catalog_image("mire1.cr2");
  pipe_data.image.width = pipe_data.image.height = 32;
  pipe_data.type = DT_DEV_PIXELPIPE_EXPORT;
  pipe_data.halide = darktable.compute_backend;
  pipe_data.image.buf_dsc = (dt_iop_buffer_dsc_t){
    .channels = 4, .datatype = TYPE_FLOAT, .cst = IOP_CS_RGB
  };
  pipe_data.nodes = g_list_append(NULL, &piece);
  piece = (dt_dev_pixelpipe_iop_t){ .module = &module, .pipe = &pipe_data, .colors = 4,
                                    .enabled = TRUE, .buf_in = roi, .buf_out = roi,
                                    .process_halide = module.process_halide };
  module.init_pipe(&module, &pipe_data, &piece);
  for(int i = 0; i < 32 * 32; i++)
    input[4*i + 3] = .375f;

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
  return 0;
}

static uint64_t layer_device;
static int canvas_uploads;

static int _trace_cairo(halide_buffer_t *base, halide_buffer_t *layer, float opacity,
                        halide_buffer_t *out)
{
  if(layer->device)
  {
    assert_null(layer->host);
    assert_true(layer->flags & halide_buffer_flag_device_dirty);
  }
  else
  {
    assert_non_null(layer->host);
    assert_true(layer->flags & halide_buffer_flag_host_dirty);
    canvas_uploads++;
  }
  return darktable.compute_backend->cairo_over(base, layer, opacity, out);
}

static int _trace_overlay(halide_buffer_t *base, halide_buffer_t *layer, float tx, float ty,
                          float cx, float cy, float ca, float sa, float sx, float sy,
                          float opacity, halide_buffer_t *out)
{
  assert_null(layer->host);
  assert_true(layer->device);
  assert_true(layer->flags & halide_buffer_flag_device_dirty);
  layer_device = layer->device;
  return darktable.compute_backend->overlay(base, layer, tx, ty, cx, cy, ca, sa, sx, sy, opacity, out);
}

static void _render_window(float *out, const dt_iop_roi_t *window)
{
  if(!dt_halide_on_device(pipe_data.halide))
  {
    module.process(&module, &piece, input, out, window, window);
    assert_false(piece.process_failed);
    return;
  }

  dt_halide_buffer_t src, dst;
  dt_halide_bind(&src, window, input);
  dt_halide_bind(&dst, window, out);
  src.buffer.flags = halide_buffer_flag_host_dirty;
  dt_halide_backend_t backend = *pipe_data.halide;
  backend.overlay = _trace_overlay;
  backend.cairo_over = _trace_cairo;
  const dt_halide_call_t call = { &backend, &src.buffer, &dst.buffer };
  assert_int_equal(piece.process_halide(&piece, &call), 0);
  assert_int_equal(halide_copy_to_host(NULL, &dst.buffer), 0);
  halide_device_free(NULL, &src.buffer);
  halide_device_free(NULL, &dst.buffer);
}

static void _render(float *out)
{
  _render_window(out, &roi);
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
  const int center = (16 * 32 + 16) * 4;
  assert_true(reference[center] > 0.f);
  assert_float_equal(reference[center + 3], input[center + 3], 0.f);
  _render_window(out, &(dt_iop_roi_t){ 16, 16, 1, 1, 1.f });
  for_four_channels(c)
    assert_float_equal(out[c], reference[center + c], 1e-6f);
  dt_dev_pixelpipe_plan(&pipe_data, &dev, NULL);
  assert_int_equal(piece.plan.output, original.output);
  _render(out);
  assert_memory_equal(out, reference, sizeof(out));

  // changing opacity retains the independently resolved layer
  const uint64_t original_device = layer_device;
  const int uploads = canvas_uploads;
  float *const opacity = module.get_p(module.params, "opacity");
  const float visible = *opacity;
  *opacity = .5f * visible;
  module.commit_params(&module, module.params, &pipe_data, &piece);
  dt_dev_pixelpipe_plan(&pipe_data, &dev, NULL);
  _render(out);
  assert_float_equal(out[center], .5f * reference[center], 1e-6f);
  if(!mode && dt_halide_on_device(pipe_data.halide))
  {
    assert_true(original_device);
    assert_int_equal(layer_device, original_device);
  }

  if(mode && dt_halide_on_device(pipe_data.halide))
  {
    assert_true(uploads > 0);
    assert_int_equal(canvas_uploads, uploads);
    input[center] = .25f;
    _render(out);
    assert_float_equal(out[center], .125f + .5f * reference[center], 1e-6f);
    assert_int_equal(canvas_uploads, uploads);
    input[center] = 0.f;
  }

  // the same samples after a new decode still have a new lifetime
  const dt_hash_t before_reload = piece.plan.operation;
  dt_mipmap_cache_evict_at_size(source, DT_MIPMAP_FULL);
  dt_dev_pixelpipe_plan(&pipe_data, &dev, NULL);
  assert_int_not_equal(piece.plan.operation, before_reload);
  _render(out);
  assert_float_equal(out[center], .5f * reference[center], 1e-6f);

  if(mode)
  {
    if(dt_halide_on_device(pipe_data.halide)) assert_int_equal(canvas_uploads, uploads + 1);
    float *const x = module.get_p(module.params, "xoffset");
    *x = .5f;
    module.commit_params(&module, module.params, &pipe_data, &piece);
    dt_dev_pixelpipe_plan(&pipe_data, &dev, NULL);
    _render(out);
    assert_float_equal(out[(16 * 32 + 3) * 4], 0.f, 0.f);
    assert_float_equal(out[(16 * 32 + 24) * 4], .5f * reference[center], 1e-6f);
    *x = 0.f;
    if(dt_halide_on_device(pipe_data.halide)) assert_int_equal(canvas_uploads, uploads + 2);
  }

  // an invisible overlay has no pixel dependency on its source
  *opacity = 0.f;
  module.commit_params(&module, module.params, &pipe_data, &piece);
  dt_dev_pixelpipe_plan(&pipe_data, &dev, NULL);
  const dt_hash_t invisible = piece.plan.output;
  _source(path, 64, 32, .5f, .5f);
  dt_mipmap_cache_evict_at_size(source, DT_MIPMAP_FULL);
  dt_dev_pixelpipe_plan(&pipe_data, &dev, NULL);
  assert_int_equal(piece.plan.output, invisible);
  _render(out);
  assert_memory_equal(out, input, sizeof(out));
  *opacity = visible;
  module.commit_params(&module, module.params, &pipe_data, &piece);
  _source(path, 64, 32, 1.f, 0.f);
  dt_mipmap_cache_evict_at_size(source, DT_MIPMAP_FULL);
  dt_dev_pixelpipe_plan(&pipe_data, &dev, NULL);

  // same id and dimensions, different pixels. only a new plan sees the change
  _source(path, 64, 32, 0.f, 1.f);
  dt_mipmap_cache_evict_at_size(source, DT_MIPMAP_FULL);
  _render(out);
  assert_memory_equal(out, reference, sizeof(out));
  // a CPU retry must use the same layer even after the file has changed
  if(mode) piece.release_device(&piece);
  module.process(&module, &piece, input, out, &roi, &roi);
  assert_false(piece.process_failed);
  for_four_channels(c)
    assert_float_equal(out[center + c], reference[center + c], 1e-5f);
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
  *(dt_imgid_t *)module.get_p(module.default_params, "imgid") = red;
  module.commit_params(&module, module.default_params, &pipe_data, &piece);
  float out[32 * 32 * 4] DT_ALIGNED_ARRAY;
  const int center = (16 * 32 + 16) * 4;
  dt_dev_pixelpipe_plan(&pipe_data, &dev, NULL);
  const dt_hash_t original = piece.plan.operation;
  _render(out);
  assert_true(out[center] > out[center + 2]);

  // an edit changes the nested value without changing the decoded source.
  // the back edge in a cycle is omitted, leaving blue over red
  _link(red, blue);
  _link(blue, red);
  dt_dev_pixelpipe_plan(&pipe_data, &dev, NULL);
  assert_int_not_equal(piece.plan.operation, original);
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
  const int init = dt_test_catalog_init(argc > 1 ? argv[1] : NULL);
  if(init) return init;
  const struct CMUnitTest tests[] = {
    cmocka_unit_test(_float), cmocka_unit_test(_legacy), cmocka_unit_test(_nested)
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
