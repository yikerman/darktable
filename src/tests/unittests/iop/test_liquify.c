/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <cmocka.h>

#include "iop/liquify.c"

#ifdef _WIN32
#include "win/main_wrapper.h"
#endif

static void _overlapping_stamps(void **state)
{
  darktable.num_openmp_threads = 1;
  dt_dev_pixelpipe_t pipe = { .iscale = 1.f, .warp_filter = dt_interpolation_new(DT_INTERPOLATION_BILINEAR) };
  dt_iop_liquify_params_t params = { 0 };
  for(int i = 0; i < 3; i++)
  {
    params.nodes[i] = (dt_liquify_path_data_t){
      .header = { .type = DT_LIQUIFY_PATH_MOVE_TO_V1, .prev = -1, .idx = i, .next = -1 },
      .warp = { .point = 32 + 24 * I, .radius = 40 + 24 * I, .strength = 40 + 24 * I,
                .control1 = .5f, .control2 = .75f, .type = DT_LIQUIFY_WARP_TYPE_LINEAR }
    };
  }

  const dt_iop_roi_t frame = { 0, 0, 64, 48, 1.f };
  const dt_iop_roi_t center = { 32, 24, 1, 1, 1.f };
  dt_iop_liquify_data_t data = { .params = params };
  dt_dev_pixelpipe_iop_t piece = { .pipe = &pipe, .data = &data, .plan.domain = frame, .iscale = 1.f };
  for(int window = 0; window < 2; window++)
  {
    const dt_iop_roi_t out = window ? center : frame;
    dt_iop_roi_t in;
    modify_roi_in(NULL, &piece, &out, &in);
    piece.processed_roi_in = in;
    piece.processed_roi_out = out;

    // three four-pixel shifts reach column 20, outside every stamp's radius
    assert_true(in.x <= 20 && in.x + in.width > 20);
    assert_true(in.y <= 24 && in.y + in.height > 24);
    const int source = (24 - in.y) * in.width + 20 - in.x;
    const int sample = (24 - out.y) * out.width + 32 - out.x;
    const float expected[] = { .75f, -.25f, 2.f, .625f };
    dt_halide_buffer_t *shared = NULL;
    for(int channels = 1; channels <= 4; channels *= 4)
    {
      float input[64 * 48 * 4] DT_ALIGNED_ARRAY = { 0.f };
      float output[64 * 48 * 4] DT_ALIGNED_ARRAY;
      memcpy(input + channels * source, expected, channels * sizeof(float));

      dt_halide_buffer_t src, dst;
      dt_halide_bind_channels(&src, &in, input, channels);
      dt_halide_bind_channels(&dst, &out, output, channels);
      const dt_halide_call_t call = { dt_halide_backend(NULL), &src.buffer, &dst.buffer };
      assert_int_equal(process_halide(&piece, &call), 0);
      assert_non_null(data.map);
      if(shared) assert_ptr_equal(shared, data.map);
      shared = data.map;
      assert_memory_equal(output + channels * sample, expected, channels * sizeof(float));
    }
  }
  _clear_map(&piece);
  assert_null(data.map);
}

int main(int argc, char *argv[])
{
  const struct CMUnitTest tests[] = {
    cmocka_unit_test(_overlapping_stamps),
  };
  return cmocka_run_group_tests(tests, NULL, NULL);
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
