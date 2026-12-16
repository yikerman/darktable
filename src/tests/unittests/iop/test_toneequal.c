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
  const float correction = data->correction_lut[4 * LUT_RESOLUTION];

  // the editor has already moved on when the worker receives the saved edit
  live.shadows = -1.f;
  live.smoothing = 1.f;
  dt_iop_toneequalizer_gui_data_t gui = { .sigma = live.smoothing };
  dt_pthread_recursive_mutex_init(&module.gui_lock);
  dev.gui_attached = TRUE;
  module.gui_data = &gui;
  assert_true(update_curve_lut(&module));
  commit_params(&module, &saved, NULL, &piece);
  assert_float_equal(data->correction_lut[4 * LUT_RESOLUTION], correction, 0.f);
  assert_float_equal(gui.sigma, live.smoothing, 0.f);

  commit_params(&module, &live, NULL, &piece);
  assert_true(data->correction_lut[4 * LUT_RESOLUTION] < correction);
  assert_memory_equal(data->factors, gui.factors, sizeof(data->factors));
  dt_pthread_mutex_destroy(&module.gui_lock);
  cleanup_pipe(&module, NULL, &piece);
}

int main(int argc, char *argv[])
{
  const struct CMUnitTest tests[] = {
    cmocka_unit_test(test_independent_curves),
  };
  return cmocka_run_group_tests(tests, NULL, NULL);
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
