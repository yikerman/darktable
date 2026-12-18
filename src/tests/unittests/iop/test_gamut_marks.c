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

#include "develop/pixelpipe_hb.c"

#include "common/interpolation.h"

#ifdef _WIN32
#include "win/main_wrapper.h"
#endif

// what colorout marks in the fourth channel reaches the end of the pipe

#define SIZE 32
static const dt_iop_roi_t roi = { .width = SIZE, .height = SIZE, .scale = 1.0f };
static dt_develop_t dev;
static dt_dev_pixelpipe_t pipe_;
static float *input, *output;

static float _mark(const size_t k)
{
  return -(float)((k + k / SIZE) % 4);
}

// module on the pipe, with one of its choices and the opacity of its blending
static void _run(const char *op, const char *field, const int choice, const float opacity,
                 const dt_iop_roi_t *window)
{
  dt_iop_module_t *module = dt_iop_get_module_from_list(dev.iop, op);
  assert_non_null(module);
  dt_dev_pixelpipe_iop_t *piece = dt_dev_distort_get_iop_pipe(&dev, &pipe_, module);
  assert_non_null(piece);
  *(int *)module->get_p(module->params, field) = choice;
  dt_develop_blend_params_t blend;
  memcpy(&blend, module->default_blendop_params, sizeof(blend));
  blend.blend_cst = DEVELOP_BLEND_CS_RGB_DISPLAY;
  blend.mask_mode = opacity < 100.f ? DEVELOP_MASK_ENABLED : DEVELOP_MASK_DISABLED;
  blend.opacity = opacity;
  module->enabled = piece->enabled = TRUE;
  dt_iop_commit_params(module, module->params, &blend, &pipe_, piece);
  dt_dev_pixelpipe_get_dimensions(&pipe_, &dev, SIZE, SIZE, &pipe_.processed_width, &pipe_.processed_height);
  dt_dev_pixelpipe_cache_begin(&pipe_);
  const dt_dev_render_request_t request = { .roi = *window };
  assert_ptr_equal(_plan_request(&pipe_, &dev, &request, NULL, NULL), piece);
  assert_int_equal(piece->plan.blend_cst != IOP_CS_NONE, opacity < 100.f);

  for(size_t k = 0; k < 4 * SIZE * SIZE; k++)
  {
    input[k] = k % 4 == 3 ? _mark(k / 4) : .1f + .8f * (k % 101) / 101.f;
    output[k] = -9.f;
  }
  dt_pipe_pixels_t image = { .format = piece->dsc_in,
                             .pixels = dt_halide_wrap(&roi, input, &piece->dsc_in) };
  dt_pipe_outputs_t readout = { 0 };
  dt_atomic_set_int(&pipe_.shutdown, DT_DEV_PIXELPIPE_PROCESSING);
  assert_true(_execute_step(piece, &image, &readout, DT_PIPE_RESULT));
  assert_int_equal(dt_halide_download(image.pixels, output), 0);
  dt_halide_free(image.pixels);
  dt_dev_pixelpipe_cache_finish(&pipe_, TRUE);
  dt_atomic_set_int(&pipe_.shutdown, DT_DEV_PIXELPIPE_STOP_NO);
  piece->enabled = FALSE;
}

static size_t _lost(void)
{
  size_t lost = 0;
  for(size_t k = 0; k < SIZE * SIZE; k++) lost += output[4 * k + 3] != _mark(k);
  return lost;
}

// random clips every channel, Floyd-Steinberg quantizes them, and blending
// writes the opacity
static void _modules(void **state)
{
  const int methods[] = { 0 /* random */, 3 /* Floyd-Steinberg 8-bit */, 5 /* auto */, 0x107 /* posterize */ };
  for(size_t i = 0; i < G_N_ELEMENTS(methods); i++)
    for(int blended = 0; blended < 2; blended++)
    {
      print_message("dither %d, %s\n", methods[i], blended ? "blended" : "alone");
      pipe_.gamut_warning.enabled = TRUE;
      _run("dither", "dither_type", methods[i], blended ? 50.f : 100.f, &roi);
      assert_int_equal(_lost(), 0);
    }
}

// error diffusion reads the whole image even for a zoomed canvas
static void _window(void **state)
{
  const dt_iop_roi_t window = { .x = 5, .y = 6, .width = 13, .height = 11, .scale = 1.f };
  pipe_.gamut_warning.enabled = TRUE;
  for(int blended = 0; blended < 2; blended++)
  {
    _run("dither", "dither_type", 3, blended ? 50.f : 100.f, &window);
    for(int y = 0; y < window.height; y++)
      for(int x = 0; x < window.width; x++)
        assert_float_equal(output[4 * (y * window.width + x) + 3],
                           _mark((window.y + y) * SIZE + window.x + x), 0.f);
  }
}

// the opacity that a mask view shows is not replaced
static void _mask_view(void **state)
{
  pipe_.gamut_warning.enabled = TRUE;
  pipe_.mask_display = DT_DEV_PIXELPIPE_DISPLAY_MASK;
  _run("dither", "dither_type", 0, 100.f, &roi);
  pipe_.mask_display = DT_DEV_PIXELPIPE_DISPLAY_NONE;
  assert_true(_lost() > 0);
}

// ahead of colorout the fourth channel is the module's own
static void _before_colorout(void **state)
{
  dt_iop_module_t *module = dt_iop_get_module_from_list(dev.iop, "dither");
  dt_dev_pixelpipe_iop_t *const piece = dt_dev_distort_get_iop_pipe(&dev, &pipe_, module);
  const int order = piece->iop_order;
  pipe_.gamut_warning.enabled = TRUE;
  piece->iop_order = dt_ioppr_get_iop_order(dev.iop_order_list, "colorout", 0) - 1;
  _run("dither", "dither_type", 0, 100.f, &roi);
  piece->iop_order = order;
  assert_true(_lost() > 0);
}

// scaling keeps the kind of a mark away from an edge, and invents none
static void _scaling(void **state)
{
  enum { IN = 200 };
  float *const in = dt_alloc_align_float(4 * IN * IN), *const out = dt_alloc_align_float(4 * 4 * IN * IN);
  const dt_iop_roi_t roi_in = { .width = IN, .height = IN, .scale = 1.f };
  for(int type = DT_INTERPOLATION_FIRST; type < DT_INTERPOLATION_LAST; type++)
    for(int step = 0; step < 3; step++)
    {
      const float scale = (const float[]){ .37f, .9f, 1.6f }[step];
      const dt_iop_roi_t roi_out = { .width = IN * scale, .height = IN * scale, .scale = scale };
      const dt_interpolation_t *const filter = dt_interpolation_new(type);
      for(int mark = DT_COLOR_TOO_SATURATED; mark < DT_COLOR_FITS; mark++)
      {
        // the left half is marked
        for(int k = 0; k < 4 * IN * IN; k++) in[k] = k % 4 == 3 && k / 4 % IN < IN / 2 ? mark : 0.f;
        dt_halide_buffer_t src, dst;
        dt_halide_bind(&src, &roi_in, in);
        dt_halide_bind(&dst, &roi_out, out);
        src.buffer.flags = halide_buffer_flag_host_dirty;
        const dt_halide_call_t call = { pipe_.halide, &src.buffer, &dst.buffer };
        assert_int_equal(dt_interpolation_resample_halide(filter, &call, &roi_in, &roi_out), 0);
        assert_int_equal(halide_copy_to_host(NULL, &dst.buffer), 0);
        halide_device_free(NULL, &src.buffer);
        halide_device_free(NULL, &dst.buffer);
        const float reach = 4.f * MAX(scale, 1.f);
        for(int k = 0; k < roi_out.width * roi_out.height; k++)
        {
          const dt_color_fit_t fit = dt_color_fit_read(out[4 * k + 3]);
          const float edge = k % roi_out.width - IN / 2 * scale;
          assert_true(fit <= DT_COLOR_FITS && fit >= DT_COLOR_TOO_SATURATED);
          if(fabsf(edge) > reach) assert_int_equal(fit, edge < 0.f ? mark : DT_COLOR_FITS);
        }
      }
    }
  assert_int_equal(dt_color_fit_read(1.f), DT_COLOR_FITS);
  assert_int_equal(dt_color_fit_read(-3.8f), DT_COLOR_TOO_SATURATED);
  dt_free_align(in);
  dt_free_align(out);
}

// the first operation that uses the target invalidates both its result and its blend
static void _target_key(void **state)
{
  const struct { const char *op; gboolean headroom; } aiming[] = {
    { "sigmoid", TRUE }, { "agx", TRUE },
    { "filmicrgb", FALSE }
  };
  for(size_t i = 0; i < G_N_ELEMENTS(aiming); i++)
  {
    dt_iop_module_t *module = dt_iop_get_module_from_list(dev.iop, aiming[i].op);
    assert_non_null(module);
    dt_dev_pixelpipe_iop_t *piece = dt_dev_distort_get_iop_pipe(&dev, &pipe_, module);
    assert_non_null(piece);
    dt_develop_blend_params_t blend;
    dt_develop_blend_init_blend_parameters(&blend, DEVELOP_BLEND_CS_RGB_SCENE);
    blend.mask_mode = DEVELOP_MASK_ENABLED;
    blend.opacity = 50.f;
    piece->enabled = TRUE;
    dt_iop_commit_params(module, module->default_params, &blend, &pipe_, piece);
    dt_dev_pixelpipe_get_dimensions(&pipe_, &dev, SIZE, SIZE, &pipe_.processed_width, &pipe_.processed_height);
    dt_hash_t before[2], with[2], blended[2];
    for(int k = 0; k < 2; k++)
    {
      pipe_.image_headroom = aiming[i].headroom && k ? 5.f : 1.f;
      const int type = !aiming[i].headroom && k ? DT_COLORSPACE_DISPLAY_P3 : DT_COLORSPACE_SRGB;
      pipe_.image_profile_info = dt_ioppr_add_profile_info_to_list(&dev, type, "", DT_INTENT_RELATIVE_COLORIMETRIC);
      assert_ptr_equal(dt_dev_pixelpipe_plan(&pipe_, &dev, NULL), piece);
      assert_int_not_equal(piece->plan.blend_cst, IOP_CS_NONE);
      before[k] = piece->plan.input;
      with[k] = piece->plan.operation;
      blended[k] = piece->plan.output;
    }
    piece->enabled = FALSE;
    assert_int_equal(before[0], before[1]);
    assert_int_not_equal(with[0], with[1]);
    assert_int_not_equal(blended[0], blended[1]);
  }
}

static void _remove_directory(const char *path)
{
  GDir *dir = g_dir_open(path, 0, NULL);
  if(!dir) return;
  const char *name;
  while((name = g_dir_read_name(dir)))
  {
    g_autofree char *child = g_build_filename(path, name, NULL);
    if(g_file_test(child, G_FILE_TEST_IS_DIR)) _remove_directory(child);
    else g_unlink(child);
  }
  g_dir_close(dir);
  g_rmdir(path);
}

int main(int argc, char *argv[])
{
  char *tmpdir = g_dir_make_tmp("darktable-gamut-marks-XXXXXX", NULL);
  if(!tmpdir) return 1;
  const char *const name = argc > 1 ? argv[1] : "cpu";
  g_autofree char *target = g_strdup_printf("compute_backend=%s", name);
  char *args[] = { "test_gamut_marks", "--library", ":memory:", "--configdir", tmpdir, "--cachedir", tmpdir,
                   "--datadir", GAMUT_MARKS_TEST_DATADIR, "--moduledir", GAMUT_MARKS_TEST_MODULEDIR,
                   "--conf", target, "-t", "2", NULL };
  int result = dt_init(G_N_ELEMENTS(args) - 1, args, FALSE, TRUE, NULL);
  if(result == 0)
  {
    const dt_halide_backend_t *const backend = dt_halide_backend(name);
    if(!backend || backend != darktable.compute_backend)
      result = 1;
    else if(dt_halide_on_device(backend))
    {
      dt_halide_buffer_t *const probe = dt_halide_alloc(backend, &roi);
      if(!probe) result = 77;
      dt_halide_free(probe);
    }
    if(result) dt_cleanup();
  }
  if(result == 0)
  {
    dt_dev_init(&dev, FALSE);
    dev.iop = dt_iop_load_modules_ext(&dev, TRUE);
    dev.iop_order_list = dt_ioppr_get_iop_order_list(NO_IMGID, FALSE);
    dt_ioppr_resync_modules_order(&dev);
    input = dt_alloc_align_float(4 * SIZE * SIZE);
    output = dt_alloc_align_float(4 * SIZE * SIZE);
    for(GList *n = dev.iop; n; n = n->next) dt_dev_publish_edit(&dev, n->data);
    dt_dev_pixelpipe_init_export(&pipe_, SIZE, SIZE, IMAGEIO_RGB | IMAGEIO_INT8, FALSE);
    dt_dev_pixelpipe_set_input(&pipe_, &dev, input, SIZE, SIZE, 1.0f);
    dt_dev_pixelpipe_create_nodes(&pipe_, &dev);
    pipe_.output_clip = TRUE;
    for(GList *n = pipe_.nodes; n; n = n->next)
      ((dt_dev_pixelpipe_iop_t *)n->data)->enabled = FALSE;
    dt_ioppr_set_pipe_work_profile_info(&dev, &pipe_, DT_COLORSPACE_LIN_REC2020, "", DT_INTENT_RELATIVE_COLORIMETRIC);
    pipe_.image.buf_dsc = (dt_iop_buffer_dsc_t){ .channels = 4, .datatype = TYPE_FLOAT, .cst = IOP_CS_RGB };

    const struct CMUnitTest tests[] = {
      cmocka_unit_test(_modules), cmocka_unit_test(_window),
      cmocka_unit_test(_mask_view), cmocka_unit_test(_before_colorout),
      cmocka_unit_test(_scaling), cmocka_unit_test(_target_key)
    };
    result = cmocka_run_group_tests(tests, NULL, NULL);
    dt_dev_pixelpipe_cleanup(&pipe_);
    dt_dev_cleanup(&dev);
    dt_free_align(input);
    dt_free_align(output);
    dt_cleanup();
  }
  _remove_directory(tmpdir);
  g_free(tmpdir);
  return result;
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
