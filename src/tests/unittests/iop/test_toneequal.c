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

#include "iop/toneequal.c"

#ifdef _WIN32
#include "win/main_wrapper.h"
#endif

static void test_independent_curves(void **state)
{
  darktable.num_openmp_threads = 1;
  dt_develop_t dev = { 0 };
  dt_iop_toneequalizer_params_t saved = { .shadows = 1.f, .smoothing = M_SQRT2_F, .feathering = 1.f };
  dt_iop_toneequalizer_params_t live = saved;
  dt_iop_module_t module = { .dev = &dev, .params = &live };
  dt_dev_pixelpipe_iop_t piece = { .module = &module };
  init_pipe(&module, NULL, &piece);
  const dt_iop_toneequalizer_data_t *const data = piece.data;
  commit_params(&module, &saved, NULL, &piece);
  const float correction = pixel_correction(-4.f, data->factors, data->smoothing);

  // the editor has already moved on when the worker receives the saved edit
  live.shadows = -1.f;
  live.smoothing = 1.f;
  dt_iop_toneequalizer_gui_data_t gui = { .sigma = live.smoothing };
  dev.gui_attached = TRUE;
  module.gui_data = &gui;
  assert_true(update_curve_lut(&module));
  commit_params(&module, &saved, NULL, &piece);
  assert_float_equal(pixel_correction(-4.f, data->factors, data->smoothing), correction, 0.f);
  assert_float_equal(gui.sigma, live.smoothing, 0.f);

  commit_params(&module, &live, NULL, &piece);
  assert_true(pixel_correction(-4.f, data->factors, data->smoothing) < correction);
  assert_memory_equal(data->factors, gui.factors, sizeof(data->factors));
  cleanup_pipe(&module, NULL, &piece);
}

static void test_luminance_outputs(void **state)
{
  darktable.num_openmp_threads = 1;
  dt_iop_module_t module = { .request_operation_display = TRUE };
  dt_dev_pixelpipe_t pipe = { .type = DT_DEV_PIXELPIPE_PREVIEW };
  const dt_iop_roi_t roi = { 0, 0, 2, 1, 1.f };
  dt_dev_pixelpipe_iop_t piece = {
    .module = &module, .pipe = &pipe, .colors = 4, .processed_roi_in = roi, .processed_roi_out = roi
  };
  dt_iop_toneequalizer_params_t p = {
    .smoothing = M_SQRT2_F, .feathering = 1.f, .details = DT_TONEEQ_NONE,
    .method = DT_TONEEQ_VALUE, .exposure_boost = 1.f
  };
  init_pipe(&module, &pipe, &piece);
  commit_params(&module, &p, &pipe, &piece);
  const float in[8] DT_ALIGNED_ARRAY = { .125f, .25f, .125f, .75f, 1.f, .5f, 0.f, .5f };
  float plain[8] DT_ALIGNED_ARRAY, out[8] DT_ALIGNED_ARRAY;
  dt_halide_buffer_t src, dst;
  dt_halide_bind(&src, &roi, (void *)in);
  dt_halide_bind(&dst, &roi, plain);
  const dt_halide_call_t call = { dt_halide_backend(NULL), &src.buffer, &dst.buffer };
  assert_int_equal(process_halide(&piece, &call), 0);
  assert_null(piece.readout);

  // the observed plane is the boosted value before display normalization
  piece.plan.readout = TRUE;
  dt_halide_bind(&dst, &roi, out);
  assert_int_equal(process_halide(&piece, &call), 0);
  assert_int_equal(piece.record_readout(&piece, &call), 0);
  assert_memory_equal(plain, out, sizeof(out));
  assert_non_null(piece.readout);
  const float *const mask = g_bytes_get_data(piece.readout->value, NULL);
  assert_float_equal(mask[0], .5f, 0.f);
  assert_float_equal(mask[1], 2.f, 0.f);
  g_clear_pointer(&piece.readout, dt_dev_readout_free);

  pipe.type = DT_DEV_PIXELPIPE_FULL;
  module.request_operation_display = FALSE;
  piece.plan.readout = FALSE;
  piece.plan.display = TRUE;
  assert_int_equal(process_halide(&piece, &call), 0);
  assert_null(piece.readout);
  assert_int_equal(pipe.mask_display, DT_DEV_PIXELPIPE_DISPLAY_PASSTHRU);
  for(int c = 0; c < 3; c++)
  {
    assert_float_equal(out[c], sqrtf(127.f / 255.f), 1e-6f);
    assert_float_equal(out[4 + c], 1.f, 0.f);
  }
  assert_float_equal(out[3], in[3], 0.f);
  assert_float_equal(out[7], in[7], 0.f);
  cleanup_pipe(&module, &pipe, &piece);
}

int main(int argc, char *argv[])
{
  const struct CMUnitTest tests[] = {
    cmocka_unit_test(test_independent_curves),
    cmocka_unit_test(test_luminance_outputs),
  };
  return cmocka_run_group_tests(tests, NULL, NULL);
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
