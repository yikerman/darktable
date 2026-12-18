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

#include "common/color_picker.h"
#include "common/rgb_norms.h"
#include "develop/imageop.h"
#include "halide/trc.h"

#ifdef _WIN32
#include "win/main_wrapper.h"
#endif

static const dt_halide_backend_t *backend;

static void _adjustment_box(void **state)
{
  const dt_iop_roi_t roi = { .x = 13, .y = 17, .width = 4, .height = 3, .scale = 1.f };
  float pixels[3][4][4] DT_ALIGNED_ARRAY = {
    [1][1] = { -.25f, .5f, .125f, 0.f }, [1][2] = { .25f, .75f, .125f, 1.f },
    [1][3] = { .125f, .5f, NAN, 1.f },
    [2][1] = { .5f, .25f, .375f, 0.f }, [2][2] = { 2.f, .625f, .875f, 0.f },
    [2][3] = { -1.f, -.5f, -.25f, 1.f }
  };
  dt_halide_buffer_t source;
  dt_halide_bind(&source, &roi, pixels);
  source.buffer.flags = halide_buffer_flag_host_dirty;
  dt_halide_buffer_t *const image = dt_halide_alloc(backend, &roi);
  assert_non_null(image);
  assert_int_equal(backend->exposure(&source.buffer, 0.f, 1.f, &image->buffer), 0);
  halide_device_free(NULL, &source.buffer);

  // the inclusive 2x2 selection contributes twelve RGB samples
  const uint32_t expected[] = { 1, 2, 2, 1, 2, 1, 1, 2 };
  uint32_t counts[8];
  halide_dimension_t bins_dim = { 0, 8, 1, 0 };
  halide_buffer_t bins = { .host = (uint8_t *)counts, .dimensions = 1, .dim = &bins_dim,
                           .type = { .code = halide_type_uint, .bits = 32 } };
  int err = backend->basicadj_histogram(&image->buffer, 1, 1, 2, 2, &bins);
  assert_int_equal(dt_halide_readback(err, &bins), 0);
  assert_memory_equal(counts, expected, sizeof(expected));

  float extrema[2];
  halide_dimension_t dim = { 0, 2, 1, 0 };
  halide_buffer_t range = { .host = (uint8_t *)extrema, .dimensions = 1, .dim = &dim,
                            .type = { .code = halide_type_float, .bits = 32 } };
  err = backend->rgblevels_measure(&image->buffer, 1, 1, 2, 2, 0, 3, &range);
  assert_int_equal(dt_halide_readback(err, &range), 0);
  assert_float_equal(extrema[0], .125f, 0.f);
  assert_float_equal(extrema[1], 2.f, 0.f);
  err = backend->rgblevels_measure(&image->buffer, 1, 1, 2, 2, 1, 1, &range);
  assert_int_equal(dt_halide_readback(err, &range), 0);
  assert_float_equal(extrema[0], .25f, 0.f);
  assert_float_equal(extrema[1], .75f, 0.f);
  err = backend->rgblevels_measure(&image->buffer, 3, 2, 3, 2, 0, 3, &range);
  assert_int_equal(dt_halide_readback(err, &range), 0);
  assert_true(extrema[0] > extrema[1]);

  err = backend->rgblevels_measure_norm(&image->buffer, 1, 1, 2, 2, DT_RGB_NORM_MAX,
                                        0.f, 1.f, 0.f, &range);
  assert_int_equal(dt_halide_readback(err, &range), 0);
  assert_float_equal(extrema[0], .5f, 0.f);
  assert_float_equal(extrema[1], 2.f, 0.f);
  err = backend->rgblevels_measure_norm(&image->buffer, 3, 1, 3, 2, DT_RGB_NORM_MAX,
                                        0.f, 1.f, 0.f, &range);
  assert_int_equal(dt_halide_readback(err, &range), 0);
  assert_float_equal(extrema[0], .5f, 0.f);
  assert_float_equal(extrema[1], .5f, 0.f);

  const float curve[] = { 0.f, .25f, 1.f }, identity[] = { -1.f, 0.f, 0.f };
  const float coeff[3][3] = { { 1.f, 1.f, 1.f }, { 1.f, 1.f, 1.f }, { 1.f, 1.f, 1.f } };
  GSList *tables = NULL;
  const dt_halide_trc_t trc = dt_halide_bind_trc(&tables, identity, curve, identity, 3);
  err = backend->rgblevels_measure_trc(&image->buffer, 1, 1, 2, 2, 0.f, 1.f, 0.f,
                                       DT_HALIDE_TRC(trc, coeff), &range);
  assert_int_equal(dt_halide_readback(err, &range), 0);
  dt_halide_clear_tables(&tables);
  assert_float_equal(extrema[0], .125f, 1e-6f);
  assert_float_equal(extrema[1], .625f, 1e-6f);
  if(dt_halide_on_device(backend)) assert_null(image->buffer.host);
  dt_halide_free(image);
}

int main(int argc, char *argv[])
{
  darktable.num_openmp_threads = 1;
  backend = dt_halide_backend(argc > 1 ? argv[1] : "cpu");
  if(!backend) return 1;
  if(dt_halide_on_device(backend))
  {
    const dt_iop_roi_t roi = { .width = 1, .height = 1, .scale = 1.f };
    dt_halide_buffer_t *const probe = dt_halide_alloc(backend, &roi);
    if(!probe) return 77;
    dt_halide_free(probe);
  }
  const struct CMUnitTest tests[] = {
    cmocka_unit_test(_adjustment_box)
  };
  const int result = cmocka_run_group_tests(tests, NULL, NULL);
  dt_halide_cleanup();
  return result;
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
