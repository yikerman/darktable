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

#include "iop/colorout.c"

#ifdef _WIN32
#include "win/main_wrapper.h"
#endif

static const dt_halide_backend_t *backend;
static dt_develop_t dev;
static dt_iop_module_t module = { .op = "colorout", .dev = &dev };

#define COUNT 12
static const dt_iop_roi_t roi = { .width = 4, .height = 3, .scale = 1.0f };

// linear Rec2020, and what becomes of it in each output
static const struct { dt_aligned_pixel_t rgb; dt_color_fit_t srgb, pq, hlg; } patches[COUNT] = {
  { { 0.f, 0.f, 0.f, 0.f }, DT_COLOR_TOO_DARK, DT_COLOR_TOO_DARK, DT_COLOR_TOO_DARK },
  { { .18f, .18f, .18f, 0.f }, DT_COLOR_FITS, DT_COLOR_FITS, DT_COLOR_FITS },
  { { .999f, .999f, .999f, 0.f }, DT_COLOR_FITS, DT_COLOR_FITS, DT_COLOR_FITS },
  { { 1.05f, 1.05f, 1.05f, 0.f }, DT_COLOR_TOO_BRIGHT, DT_COLOR_FITS, DT_COLOR_FITS },
  { { 4.8f, 4.8f, 4.8f, 0.f }, DT_COLOR_TOO_BRIGHT, DT_COLOR_FITS, DT_COLOR_FITS },
  // 1000 nits is 4.93 times reference white
  { { 5.1f, 5.1f, 5.1f, 0.f }, DT_COLOR_TOO_BRIGHT, DT_COLOR_FITS, DT_COLOR_TOO_BRIGHT },
  { { 50.f, 50.f, 50.f, 0.f }, DT_COLOR_TOO_BRIGHT, DT_COLOR_TOO_BRIGHT, DT_COLOR_TOO_BRIGHT },
  // the green of Rec2020
  { { 0.f, .4f, 0.f, 0.f }, DT_COLOR_TOO_SATURATED, DT_COLOR_FITS, DT_COLOR_FITS },
  { { .3f, .25f, .2f, 0.f }, DT_COLOR_FITS, DT_COLOR_FITS, DT_COLOR_FITS },
  { { .2f, .3f, -.05f, 0.f }, DT_COLOR_TOO_SATURATED, DT_COLOR_TOO_SATURATED, DT_COLOR_TOO_SATURATED },
  { { -.02f, -.02f, -.02f, 0.f }, DT_COLOR_TOO_DARK, DT_COLOR_TOO_DARK, DT_COLOR_TOO_DARK },
  { { .5f, .5f, .5f, 0.f }, DT_COLOR_FITS, DT_COLOR_FITS, DT_COLOR_FITS }
};

static const dt_color_warning_t none = { 0 };
// only what is lost: below 8-bit sRGB's first code, and above the maximum
static const dt_color_warning_t limits = { .enabled = TRUE, .lower = 1.5e-4f, .upper = 1.f };

static void _render_colors(const dt_colorspaces_color_profile_type_t type, const float peak,
                           const dt_color_warning_t warning, const dt_iop_color_intent_t intent,
                           const dt_aligned_pixel_t *const colors, dt_aligned_pixel_t *const out)
{
  dt_iop_colorout_params_t p = { .type = type, .intent = intent, .peak = peak };
  dt_dev_pixelpipe_t pipe = { .type = DT_DEV_PIXELPIPE_FULL, .icc = DT_COLOR_TARGET_NONE,
                              .proof = DT_PROOF_NONE, .gamut_warning = warning };
  dt_dev_pixelpipe_iop_t piece = { .pipe = &pipe, .module = &module, .colors = 4, .enabled = TRUE };
  init_pipe(&module, &pipe, &piece);
  assert_int_equal((uintptr_t)piece.data % _Alignof(dt_iop_colorout_data_t), 0);
  commit_params(&module, (dt_iop_params_t *)&p, &pipe, &piece);
  assert_int_equal(pipe.output_encoding.type, 0);
  assert_int_equal(pipe.colorout_encoding.type, type);

  dt_aligned_pixel_t lab[COUNT];
  const dt_iop_order_iccprofile_info_t *work =
    dt_ioppr_add_profile_info_to_list(&dev, DT_COLORSPACE_LIN_REC2020, "", DT_INTENT_RELATIVE_COLORIMETRIC);
  for(int k = 0; k < COUNT; k++)
  {
    dt_aligned_pixel_t xyz;
    dt_apply_transposed_color_matrix(colors[k], work->matrix_in_transposed, xyz);
    dt_XYZ_to_Lab(xyz, lab[k]);
    lab[k][3] = 0.0f;
  }
  // a cache line holds what an earlier run left
  for(int k = 0; k < COUNT; k++)
    for(int c = 0; c < 4; c++) out[k][c] = -3.f;
  if(dt_conf_get_bool("plugins/lighttable/export/force_lcms2"))
  {
    assert_null(piece.process_halide);
    process(&module, &piece, lab, out, &roi, &roi);
    assert_false(piece.process_failed);
  }
  else
  {
    assert_non_null(piece.process_halide);
    dt_halide_buffer_t src, dst;
    dt_halide_bind(&src, &roi, lab);
    dt_halide_bind(&dst, &roi, out);
    src.buffer.flags = halide_buffer_flag_host_dirty;
    const dt_halide_call_t call = { backend, &src.buffer, &dst.buffer };
    assert_int_equal(piece.process_halide(&piece, &call), 0);
    assert_int_equal(halide_copy_to_host(NULL, &dst.buffer), 0);
    halide_device_free(NULL, &src.buffer);
    halide_device_free(NULL, &dst.buffer);
  }
  dt_halide_clear_tables(&piece.tables);
  dt_halide_clear_tables(&pipe.profile_tables);
  cleanup_pipe(&module, &pipe, &piece);
}

static void _render_intent(const dt_colorspaces_color_profile_type_t type, const float peak,
                           const dt_color_warning_t warning, const dt_iop_color_intent_t intent,
                           dt_aligned_pixel_t *const out)
{
  dt_aligned_pixel_t colors[COUNT];
  for(int k = 0; k < COUNT; k++) copy_pixel(colors[k], patches[k].rgb);
  _render_colors(type, peak, warning, intent, colors, out);
}

static void _render(const dt_colorspaces_color_profile_type_t type, const float peak,
                    const dt_color_warning_t warning, dt_aligned_pixel_t *const out)
{
  _render_intent(type, peak, warning, DT_INTENT_RELATIVE_COLORIMETRIC, out);
}

// the same colors are marked on both paths, and only by their light, which
// a transfer function does not change
static void _warning(void **state)
{
  dt_aligned_pixel_t srgb[COUNT], pq[COUNT], hlg[COUNT], linear[COUNT];
  _render(DT_COLORSPACE_SRGB, 203.f, limits, srgb);
  _render(DT_COLORSPACE_PQ_REC2020, 1000.f, limits, pq);
  _render(DT_COLORSPACE_HLG_REC2020, 1000.f, limits, hlg);
  _render(DT_COLORSPACE_LIN_REC2020, 203.f, limits, linear);
  for(int k = 0; k < COUNT; k++)
  {
    print_message("patch %d\n", k);
    assert_int_equal((int)srgb[k][3], patches[k].srgb);
    assert_int_equal((int)pq[k][3], patches[k].pq);
    assert_int_equal((int)hlg[k][3], patches[k].hlg);
    // a linear file holds any color
    assert_int_equal((int)linear[k][3], DT_COLOR_FITS);
    for(int c = 0; c < 3; c++) assert_float_equal(linear[k][c], patches[k].rgb[c], 2e-3f * MAX(1.f, patches[k].rgb[c]));
  }
}

// a warning only marks, and the target peak is not a limit
static void _marks_only(void **state)
{
  const dt_colorspaces_color_profile_type_t types[] = { DT_COLORSPACE_SRGB, DT_COLORSPACE_PQ_REC2020, DT_COLORSPACE_HLG_REC2020 };
  for(size_t i = 0; i < G_N_ELEMENTS(types); i++)
  {
    dt_aligned_pixel_t plain[COUNT], marked[COUNT], low[COUNT];
    _render(types[i], 1000.f, none, plain);
    _render(types[i], 1000.f, limits, marked);
    _render(types[i], 300.f, limits, low);
    for(int k = 0; k < COUNT; k++)
    {
      assert_true(plain[k][3] == 0.f);
      assert_memory_equal(plain[k], marked[k], 3 * sizeof(float));
      assert_memory_equal(low[k], marked[k], sizeof(low[k]));
    }
  }
}

// the lower threshold is the same light in every output, and says nothing
// about bright colors or about a dark one with a low channel
static void _lower_threshold(void **state)
{
  const dt_colorspaces_color_profile_type_t types[] = { DT_COLORSPACE_SRGB, DT_COLORSPACE_ADOBERGB,
                                                        DT_COLORSPACE_PQ_REC2020, DT_COLORSPACE_HLG_REC2020 };
  const float levels[] = { -12.69f, -8.f, -5.3f };
  for(size_t i = 0; i < G_N_ELEMENTS(types); i++)
    for(size_t l = 0; l < G_N_ELEMENTS(levels); l++)
    {
      print_message("profile %d, %.2f EV\n", types[i], levels[l]);
      const float lower = exp2f(levels[l]), below = lower * .97f, above = lower * 1.03f;
      const dt_aligned_pixel_t colors[COUNT] = {
        { 0.f, 0.f, 0.f }, { below, below, below }, { above, above, above },
        // brown, whose blue is far below the threshold for some levels
        { .08f, .05f, .012f }, { .99f, .99f, .99f }, { .2f, .3f, -.05f }
      };
      dt_aligned_pixel_t out[COUNT];
      _render_colors(types[i], 1000.f, (dt_color_warning_t){ TRUE, lower, 1.f },
                     DT_INTENT_RELATIVE_COLORIMETRIC, colors, out);
      assert_int_equal((int)out[0][3], DT_COLOR_TOO_DARK);
      assert_int_equal((int)out[1][3], DT_COLOR_TOO_DARK);
      assert_int_equal((int)out[2][3], DT_COLOR_FITS);
      assert_int_equal((int)out[3][3], DT_COLOR_FITS);
      assert_int_equal((int)out[4][3], DT_COLOR_FITS);
      assert_int_equal((int)out[5][3], DT_COLOR_TOO_SATURATED);
    }
}

// the upper threshold is a part of what the output holds: white, 10000 nits
// or 1000 nits. below 100% it marks the maximum itself, which a tone mapper
// that clips writes
static void _upper_threshold(void **state)
{
  const struct { dt_colorspaces_color_profile_type_t type; float most; } outputs[] = {
    { DT_COLORSPACE_SRGB, 1.f }, { DT_COLORSPACE_PQ_REC2020, 10000.f / 203.f }, { DT_COLORSPACE_HLG_REC2020, 1000.f / 203.f } };
  const struct { float upper; dt_color_fit_t mid, near, most, over; } cases[] = {
    { 1.f, DT_COLOR_FITS, DT_COLOR_FITS, DT_COLOR_FITS, DT_COLOR_TOO_BRIGHT },
    { .9999f, DT_COLOR_FITS, DT_COLOR_FITS, DT_COLOR_TOO_BRIGHT, DT_COLOR_TOO_BRIGHT },
    { .9f, DT_COLOR_FITS, DT_COLOR_TOO_BRIGHT, DT_COLOR_TOO_BRIGHT, DT_COLOR_TOO_BRIGHT } };
  for(size_t i = 0; i < G_N_ELEMENTS(outputs); i++)
    for(size_t l = 0; l < G_N_ELEMENTS(cases); l++)
    {
      print_message("profile %d, %.2f%%\n", outputs[i].type, 100.f * cases[l].upper);
      const float parts[] = { .8f, .97f, 1.f, 1.01f };
      dt_aligned_pixel_t colors[COUNT] = { { 0 } }, out[COUNT];
      for(size_t k = 0; k < G_N_ELEMENTS(parts); k++)
        for(int c = 0; c < 3; c++) colors[k][c] = parts[k] * outputs[i].most;
      _render_colors(outputs[i].type, 1000.f, (dt_color_warning_t){ TRUE, limits.lower, cases[l].upper },
                     DT_INTENT_RELATIVE_COLORIMETRIC, colors, out);
      assert_int_equal((int)out[0][3], cases[l].mid);
      assert_int_equal((int)out[1][3], cases[l].near);
      assert_int_equal((int)out[2][3], cases[l].most);
      assert_int_equal((int)out[3][3], cases[l].over);
    }
}

// a matrix profile has one conversion. old edits can hold any intent for it
static void _intents(void **state)
{
  dt_aligned_pixel_t relative[COUNT], other[COUNT];
  _render(DT_COLORSPACE_SRGB, 203.f, none, relative);
  for(int intent = 0; intent < DT_INTENT_LAST; intent++)
  {
    _render_intent(DT_COLORSPACE_SRGB, 203.f, none, intent, other);
    assert_memory_equal(relative, other, sizeof(relative));
  }
}

// littlecms writes no fourth channel
static void _forced_lcms(void **state)
{
  dt_conf_set_bool("plugins/lighttable/export/force_lcms2", TRUE);
  dt_aligned_pixel_t linear[COUNT];
  _render(DT_COLORSPACE_LIN_REC2020, 203.f, limits, linear);
  dt_conf_set_bool("plugins/lighttable/export/force_lcms2", FALSE);
  for(int k = 0; k < COUNT; k++) assert_true(linear[k][3] == 0.f);
}

// the overlay takes the working RGB, also of an image without a history
static void _sink_without_encoding(void **state)
{
  const dt_iop_colorout_params_t p = { .type = DT_COLORSPACE_SRGB, .peak = 203.f };
  dt_dev_pixelpipe_t pipe = { .type = DT_DEV_PIXELPIPE_FULL, .icc = DT_COLOR_TARGET_NONE,
                              .proof = DT_PROOF_NONE, .gamut_warning = none,
                              .output.image.type = DT_COLORSPACE_NONE };
  dt_dev_pixelpipe_iop_t piece = { .pipe = &pipe, .module = &module, .colors = 4, .enabled = TRUE };
  init_pipe(&module, &pipe, &piece);
  commit_params(&module, (dt_iop_params_t *)&p, &pipe, &piece);
  assert_false(piece.enabled);
  dt_halide_clear_tables(&piece.tables);
  dt_halide_clear_tables(&pipe.profile_tables);
  cleanup_pipe(&module, &pipe, &piece);
}

static void _migration(void **state)
{
  typedef struct { int type; char filename[DT_IOP_COLOR_ICC_LEN]; int intent; } v5_t;
  const struct { int type; float peak; } cases[] = {
    { DT_COLORSPACE_SRGB, 203.f }, { DT_COLORSPACE_DISPLAY_P3, 203.f }, { DT_COLORSPACE_LIN_REC2020, 203.f },
    { DT_COLORSPACE_PQ_P3, 1000.f }, { DT_COLORSPACE_HLG_REC2020, 1000.f }
  };
  for(size_t i = 0; i < G_N_ELEMENTS(cases); i++)
  {
    const v5_t old = { .type = cases[i].type, .intent = DT_INTENT_SATURATION };
    void *params = NULL;
    int32_t size = 0;
    int version = 0;
    assert_int_equal(legacy_params(&module, &old, 5, &params, &size, &version), 0);
    assert_int_equal(size, sizeof(dt_iop_colorout_params_t));
    assert_int_equal(version, 6);
    const dt_iop_colorout_params_t *p = params;
    assert_int_equal(p->type, cases[i].type);
    assert_int_equal(p->intent, DT_INTENT_SATURATION);
    assert_true(p->peak == cases[i].peak);
    assert_false(p->bpc);
    free(params);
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
  const char *const name = argc > 1 ? argv[1] : "cpu";
  g_autofree char *target = g_strdup_printf("compute_backend=%s", name);
  char *tmpdir = g_dir_make_tmp("darktable-colorout-XXXXXX", NULL);
  if(!tmpdir) return 1;
  char *args[] = { "test_colorout", "--library", ":memory:", "--configdir", tmpdir, "--cachedir", tmpdir,
                   "--datadir", COLOROUT_TEST_DATADIR, "--moduledir", COLOROUT_TEST_MODULEDIR,
                   "--conf", target, "-t", "2", NULL };
  int result = dt_init(G_N_ELEMENTS(args) - 1, args, FALSE, FALSE, NULL);
  if(result == 0)
  {
    backend = dt_halide_backend(name);
    if(!backend)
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
    dt_iop_module_so_t so = { 0 };
    module.so = &so;
    const struct CMUnitTest tests[] = {
      cmocka_unit_test(_warning), cmocka_unit_test(_marks_only), cmocka_unit_test(_lower_threshold),
      cmocka_unit_test(_upper_threshold), cmocka_unit_test(_intents),
      cmocka_unit_test(_forced_lcms), cmocka_unit_test(_sink_without_encoding), cmocka_unit_test(_migration)
    };
    result = cmocka_run_group_tests(tests, NULL, NULL);
    for(GList *l = dev.allprofile_info; l; l = l->next) dt_ioppr_free_profile_info(l->data);
    g_list_free(dev.allprofile_info);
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
