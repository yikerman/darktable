/*
    This file is part of darktable,
    Copyright (C) 2020-2023 darktable developers.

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
/*
 * cmocka unit tests for the module iop/filmicrgb.c
 *
 * Please see README.md for more detailed documentation.
 */
#include <limits.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <math.h>

#include <cmocka.h>

#include "../util/assert.h"
#include "../util/tracing.h"
#include "../util/testimg.h"

// mocked by renaming the calls, not with the linker's --wrap, which macOS's
// linker lacks. filmicrgb.c is compiled into this file, so this reaches it
#define dt_iop_color_picker_reset __wrap_dt_iop_color_picker_reset

#include "iop/filmicrgb.c"

#undef dt_iop_color_picker_reset

#ifdef _WIN32
#include "win/main_wrapper.h"
#endif

/*
 * DEFINITIONS
 */

// epsilon for floating point comparison (1e-6 is approximately 20 EV below pure
// white):
#define E 1e-6f

/*
 * MOCKED FUNCTIONS
 */

void __wrap_dt_iop_color_picker_reset(dt_iop_module_t *module, gboolean update)
{
  check_expected_ptr(module);
  /* cmocka 1.1.8 deprecated the untyped check_expected() in favour of the
     width-explicit variants, and the tests are built with -Werror, so the old
     spelling is a hard build failure there. Keep both spellings: the typed
     macro does not exist in cmocka 1.1.0, which the build still accepts. */
#ifdef check_expected_int
  check_expected_int(update);
#else
  check_expected(update);
#endif
}


/*
 * TEST FUNCTIONS
 */

static void test_name(void **state)
{
  assert_string_equal(name(), "filmic rgb");
}

static void test_default_group(void **state)
{
  assert_int_equal(default_group(), IOP_GROUP_TONE | IOP_GROUP_TECHNICAL);
}

static void _render(const dt_dev_pixelpipe_iop_t *piece, const void *input, void *output,
                    const dt_iop_roi_t *roi_in, const dt_iop_roi_t *roi_out)
{
  dt_halide_buffer_t src, dst;
  dt_halide_bind(&src, roi_in, (void *)input);
  dt_halide_bind(&dst, roi_out, output);
  const dt_halide_call_t call = { dt_halide_backend(NULL), &src.buffer, &dst.buffer };
  assert_int_equal(process_halide(piece, &call), 0);
}

static void test_mask_without_reconstruction(void **state)
{
  darktable.num_openmp_threads = 1;
  dt_iop_module_t module = { 0 };
  dt_dev_pixelpipe_t pipe = { .type = DT_DEV_PIXELPIPE_FULL };
  dt_iop_filmicrgb_data_t data = { .normalize = 1.f, .reconstruct_feather = 1.f };
  dt_dev_pixelpipe_iop_t piece = {
    .module = &module, .pipe = &pipe, .data = &data, .colors = 4, .iscale = 1.f, .plan.display = TRUE
  };
  const dt_iop_roi_t roi = { 0, 0, 2, 1, 1.f };
  const float in[8] DT_ALIGNED_ARRAY = { 0.f, 0.f, 0.f, 1.f, 1.f, 0.f, 0.f, 1.f };
  float out[8] DT_ALIGNED_ARRAY;
  _render(&piece, in, out, &roi, &roi);
  for(int c = 0; c < 3; c++)
  {
    assert_float_equal(out[c], 1.f / 3.f, E);
    assert_float_equal(out[4 + c], .5f, E);
  }
  assert_float_equal(out[3], 1.f, E);
  assert_float_equal(out[7], 1.f, E);
}

static void test_clamp_simd(void **state)
{
  for(float x = -0.5f; x <= 1.5f; x += 0.1f)
  {
    if(x < 0.0f)
    {
      assert_float_equal(clamp_simd(x), 0.0f, E);
    }
    else if(x > 1.0f)
    {
      assert_float_equal(clamp_simd(x), 1.0f, E);
    }
    else
    {
      assert_float_equal(clamp_simd(x), x, E);
    }
  }
}

static void test_pixel_rgb_norm_power(void **state)
{
  Testimg *ti;

  TR_STEP("verify that norm is correct and in ]0.0; 1.0] for rgb values "
    "in ]0.0; 1.0]");
  ti = testimg_gen_rgb_space(TESTIMG_STD_WIDTH);
  for_testimg_pixels_p_xy(ti)
  {
    p[3] = 2.0f;  // to make sure pixel[3] has no influence
    float norm = pixel_rgb_norm_power(p);
    TR_DEBUG("pixel={%e, %e, %e) => norm=%e", p[0], p[1], p[2], norm);
    float numerator = p[0] * p[0] * p[0] + p[1] * p[1] * p[1] + p[2] * p[2] * p[2];
    float denominator = p[0] * p[0] + p[1] * p[1] + p[2] * p[2];
    float exp_norm = numerator / denominator;
    assert_float_equal(norm, exp_norm, E);
    assert_true(norm > 0.0f);
    assert_true(norm <= 1.0f + 1e-6f);
  }
  testimg_free(ti);

  TR_STEP("verify that norm is equal to pixel (r=g=b) value on greyscale "
    "values");
  ti = testimg_gen_grey_space(TESTIMG_STD_WIDTH);
  for_testimg_pixels_p_xy(ti)
  {
    p[3] = 2.0f;  // to make sure pixel[3] has no influence
    float norm = pixel_rgb_norm_power(p);
    TR_DEBUG("pixel={%e, %e, %e) => norm=%e", p[0], p[1], p[2], norm);
    assert_float_equal(norm, p[0], E);
  }
  testimg_free(ti);

  TR_STEP("verify that norm is in ]0; +inf[ for bad greyscale pixels in "
    "]0;  +inf[");
  TR_BUG("norm is undefined for extreme values, thus values outside "
    "[1e-6; 1e6] are excluded from assertion.");
  ti = testimg_gen_grey_max_dr();
  for_testimg_pixels_p_xy(ti)
  {
    float norm = pixel_rgb_norm_power(p);
    TR_DEBUG("pixel={%e, %e, %e) => norm=%e", p[0], p[1], p[2], norm);
    if(p[0] > 1e-6 && p[0] < 1e6)
    {
      assert_true(norm > 0.0f);
      assert_true(norm <= FLT_MAX);
    }
  }
  testimg_free(ti);

  TR_STEP("verify that norm is in ]0; +inf[ for bad negative greyscale pixels "
    "in ]-inf; 0]");
  TR_BUG("norm is undefined for extreme values, thus values outside "
    "[1e-6; 1e6] are excluded from assertion.");
  TR_BUG("norm is 0 if input is 0.");
  ti = testimg_gen_grey_max_dr_neg();
  for_testimg_pixels_p_xy(ti)
  {
    float norm = pixel_rgb_norm_power(p);
    TR_DEBUG("pixel={%e, %e, %e) => norm=%e", p[0], p[1], p[2], norm);
    if(fabsf(p[0]) > 1e-6 && fabsf(p[0]) < 1e6)
    {
      assert_true(norm > 0.0f);
      assert_true(norm <= FLT_MAX);
    }
    if(p[0] > -FLT_MIN && p[0] < FLT_MIN) // translates to: if(p[0] == 0)
    {
      assert_float_equal(norm, 0.0f, FLT_MIN);
    }
  }
  testimg_free(ti);
}

static void test_get_pixel_norm(void **state)
{
  Testimg *ti;
  // dt_iop_order_iccprofile_info_t work_profile; // see TODOs below

  TR_STEP("verify that max-rgb norm is correct and in ]0.0; 1.0] for rgb "
    "values in ]0.0; 1.0]");
  ti = testimg_gen_rgb_space(TESTIMG_STD_WIDTH);
  for_testimg_pixels_p_xy(ti)
  {
    p[3] = 2.0f;  // to make sure pixel[3] has no influence
    float norm = get_pixel_norm(p, DT_FILMIC_METHOD_MAX_RGB, NULL);
    TR_DEBUG("pixel={%e, %e, %e, %e} => norm=%e", p[0], p[1], p[2], p[3], norm);
    assert_float_equal(norm, fmax(p[0], fmax(p[1], p[2])), E);
    assert_true(norm > 0.0f);
    assert_true(norm <= 1.0f + E);
  }
  testimg_free(ti);

  TR_STEP("verify that max-rgb norm is equal to pixel (r=g=b) value on "
    "greyscale values");
  ti = testimg_gen_grey_space(TESTIMG_STD_WIDTH);
  for_testimg_pixels_p_xy(ti)
  {
    p[3] = 2.0f;  // to make sure pixel[3] has no influence
    float norm = get_pixel_norm(p, DT_FILMIC_METHOD_MAX_RGB, NULL);
    TR_DEBUG("pixel={%e, %e, %e) => norm=%e", p[0], p[1], p[2], norm);
    assert_float_equal(norm, p[0], E);
  }
  testimg_free(ti);

  TR_STEP("verify that max-rgb norm is in ]0; +inf[ for bad greyscale pixels "
    "in ]0;  +inf[");
  ti = testimg_gen_grey_max_dr();
  for_testimg_pixels_p_xy(ti)
  {
    float norm = get_pixel_norm(p, DT_FILMIC_METHOD_MAX_RGB, NULL);
    TR_DEBUG("pixel={%e, %e, %e, %e} => norm=%e", p[0], p[1], p[2], p[3], norm);
    assert_true(norm > 0.0f);
    assert_true(norm <= FLT_MAX);
  }
  testimg_free(ti);

  TR_STEP("verify that max-rgb norm is in ]0; +inf[ for bad negative greyscale "
    "pixels in ]-inf; 0]");
  TR_BUG("max-rgb norm is unbounded and negative for pixels with all-negative "
    "colors.");
  ti = testimg_gen_grey_max_dr_neg();
  for_testimg_pixels_p_xy(ti)
  {
    float norm = get_pixel_norm(p, DT_FILMIC_METHOD_MAX_RGB, NULL);
    TR_DEBUG("pixel={%e, %e, %e, %e} => norm=%e", p[0], p[1], p[2], p[3], norm);
    // bug: assert_true(norm > 0.0f);
    assert_true(norm <= FLT_MAX);
  }
  testimg_free(ti);

  TR_STEP("verify luminance-y norm (verify subsequent function calls)");
  // TODO: find out how to mock inline functions!

  TR_STEP("verify power norm (verify subsequent function calls)");
  // note: the norm itself is verified in test_pixel_rgb_norm_power(), so here
  // we only verify that the function pixel_rgb_norm_power() is called.
  // TODO: find out how to mock inline functions!
}

static void test_log_tonemapping_v2(void **state)
{
  Testimg *ti;
  float grey = 0.1845f;
  float dyn_range = TESTIMG_STD_DYN_RANGE_EV;
  float black = log2f(1.0f/grey) - dyn_range;
  const float MIN = 0.0f;
  const float MAX = 1.0f;

  TR_STEP("verify that output is equal to log-mapped input for equal dynamic "
    "range and grey/black points");
  ti = testimg_gen_grey_space(TESTIMG_STD_WIDTH);
  for_testimg_pixels_p_xy(ti)
  {
    float ret = log_tonemapping_v2_1ch(p[0], grey, black, dyn_range);
    TR_DEBUG("%e => %e", p[0], ret);
    float exp = testimg_val_to_log(p[0]);
    if(exp < MIN)
    {
      assert_float_equal(ret, MIN, E);  // bound to -16EV
    }
    else
    {
      assert_float_equal(ret, exp, E);
    }
  }
  testimg_free(ti);

  TR_STEP("verify that output is 1 EV brighter (and clipped to [0; 1]) when "
    "grey is set to half");
  ti = testimg_gen_grey_space(TESTIMG_STD_WIDTH);
  for_testimg_pixels_p_xy(ti)
  {
    float ret = log_tonemapping_v2_1ch(p[0], (grey / 2.0f), black, dyn_range);
    TR_DEBUG("%e => %e", p[0], ret);
    float exp = testimg_val_to_log(p[0] * 2.0f);  // *2.0 means +1EV
    if(exp < MIN)
    {
      assert_float_equal(ret, MIN, E);  // bound to 2^-16
    }
    else if(exp > MAX)
    {
      assert_float_equal(ret, MAX, E);  // bound to 1.0
    }
    else
    {
      assert_float_equal(ret, exp, E);
    }
  }
  testimg_free(ti);

  TR_STEP("verify that output is bound to [0; 1] for all non-negative values");
  ti = testimg_gen_grey_max_dr();
  for_testimg_pixels_p_xy(ti)
  {
    float ret = log_tonemapping_v2_1ch(p[0], grey, black, dyn_range);
    TR_DEBUG("{%e, %e, %e, %e} => %e", p[0], p[1], p[2], p[3], ret);
    assert_true(ret >= MIN);
    assert_true(ret <= MAX);
  }
  testimg_free(ti);

  TR_STEP("verify that output is bound to [0; 1] for all negative values "
    "(incl. 0.0)");
  ti = testimg_gen_grey_max_dr_neg();
  for_testimg_pixels_p_xy(ti)
  {
    float ret = log_tonemapping_v2_1ch(p[0], grey, black, dyn_range);
    TR_DEBUG("{%e, %e, %e, %e} => %e", p[0], p[1], p[2], p[3], ret);
    assert_true(ret >= MIN);
    assert_true(ret <= MAX);
  }
  testimg_free(ti);
}

static void test_filmic_spline(void **state)
{
  // TODO: write tests for the method test_filmic_spline
  //
  // The problem with this method is that it needs the spline parameters that
  // are hard to figure out. We could call dt_iop_filmic_rgb_compute_spline() to
  // get the parameters but then it is still hard to estimate what the asserts
  // should look like.
  //
  // Done a code review of the method test_filmic_spline() and I think it is ok.

  TR_NOTE("method verified by code review only since it is hard to test it and "
    "the benefit is questionable");
}

// helper method to map gui saturation to internally used one:
static float saturation_gui_to_internal(float saturation_percent)
{
  // TODO: there is a flaw in conversion of saturation from gui value to
  // internal value. Discussed this with @aurelienpierre and decision was to
  // leave it for the moment (Feb 2020). This code here needs to be adapted when
  // the bug gets fixed.

  TR_BUG("saturation conversion from gui to internal is wrong");
  return (2.0f * saturation_percent / 100.0f + 1.0f);  // copied from filmicrgb.c
  //fix: return 100.0f / fmaxf(100.0f - saturation_percent, 1e-6);
}

static void test_filmic_desaturate_v1(void **state)
{
  Testimg *ti;

  // input values
  float lattitude_min = 0.2;
  float lattitude_max = 0.2;  // symmetrical
  float saturation_percent = 5.0f;

  // computed values
  // copied 2 lines from filmicrgb.c:
  float sigma_toe = powf(lattitude_min / 3.0f, 2.0f);
  float sigma_shoulder = powf(lattitude_max / 3.0f, 2.0f);

  float saturation = saturation_gui_to_internal(saturation_percent);

  TR_STEP("verify values are correct for different latitudes");
  TR_BUG("values inside latitude are not always 1.0 (but very close), "
    "especially at the borders");
  for(float latitude_min = 0.1f; latitude_min < 0.5f + E; latitude_min += 0.1f)
  {
    for(float latitude_max = 0.1f; latitude_max < 0.5f + E; latitude_max += 0.1f)
    {
      TR_DEBUG("saturation=%e", saturation);
      TR_DEBUG("latitude_min=%e", latitude_min);
      TR_DEBUG("latitude_max=%e", latitude_max);

      // copied 2 lines from filmicrgb.c:
      sigma_toe = powf(lattitude_min / 3.0f, 2.0f);
      sigma_shoulder = powf(lattitude_max / 3.0f, 2.0f);

      TR_DEBUG("sigma_toe=%e", sigma_toe);
      TR_DEBUG("sigma_shoulder=%e", sigma_shoulder);

      // filmic_desaturate works in log space:
      // create image with values from 0.0 to 1.0 in 0.05 steps:
      ti = testimg_to_log(testimg_gen_grey_space(21));
      for_testimg_pixels_p_yx(ti)
      {
        float ret =
          filmic_desaturate_v1(p[0], sigma_toe, sigma_shoulder, saturation);
        TR_DEBUG("%e => %e", p[0], ret);

        if(lattitude_min == lattitude_max)
        {
          // values symmetric (due to sigma_shoulder = sigma_toe):
          float *p1 = get_pixel(ti, ti->width - x - 1, y);
          float exp = filmic_desaturate_v1(p1[0], sigma_toe, sigma_shoulder,
            saturation);
          assert_float_equal(ret, exp, E);
        }

        // values correct on extreme borders:
        if(x == 0 || x == ti->width - 1)
        {
          assert_float_equal(ret, 1.0f - 1.0f / saturation, E);
        }

        //bug: values close to 1.0 during latitude, not exactly 1.0:
        if(x > (lattitude_min * ti->width) &&
            x < ((1.0f - lattitude_max) * ti->width - 1))
        {
          assert_float_equal(ret, 1.0f, 1e-2);
        }
      }
      testimg_free(ti);
    }
  }

  TR_STEP("verify return value is always 1.0 when saturation is set to maximum");
  TR_BUG("values inside latitude are not always 1.0 (but very close), "
    "especially at the borders");
  // create image with values from 0.0 to 1.0 in 0.05 steps:
  ti = testimg_to_log(testimg_gen_grey_space(21));
  saturation = saturation_gui_to_internal(1e6); // TODO: take 100%
  for_testimg_pixels_p_xy(ti)
  {
    float ret = filmic_desaturate_v1(p[0], sigma_toe, sigma_shoulder, saturation);
    TR_DEBUG("%e => %e", p[0], ret);
    //bug: values close to 1.0 during latitude, not exactly 1.0:
    assert_float_equal(ret, 1.0f, 1e-2);
  }
  // set saturation back:
  saturation = saturation_gui_to_internal(saturation_percent);
  testimg_free(ti);

  TR_STEP("verify output is in ]0; 1] for bad values in ]0; +inf[");
  ti = testimg_gen_grey_max_dr();
  for_testimg_pixels_p_xy(ti)
  {
    float ret = filmic_desaturate_v1(p[0], sigma_toe, sigma_shoulder, saturation);
    TR_DEBUG("{%e} => %e", p[0], ret);
    assert_true(ret > 0.0f);
    assert_true(ret <= 1.0f);
  }
  testimg_free(ti);

  TR_STEP("verify output is in ]0; 1] for bad negative values in ]-inf; 0]");
  ti = testimg_gen_grey_max_dr_neg();
  for_testimg_pixels_p_xy(ti)
  {
    float ret = filmic_desaturate_v1(p[0], sigma_toe, sigma_shoulder, saturation);
    TR_DEBUG("{%e} => %e", p[0], ret);
    assert_true(ret > 0.0f);
    assert_true(ret <= 1.0f);
  }
  testimg_free(ti);
}

static void test_linear_saturation(void **state)
{
  dt_iop_order_iccprofile_info_t profile = { .matrix_in[1] = { .2126f, .7152f, .0722f } };
  dt_dev_pixelpipe_t pipe = { .work_profile_info = &profile };
  dt_iop_filmicrgb_data_t data = {
    .version = DT_FILMIC_COLORSCIENCE_V1, .preserve_color = DT_FILMIC_METHOD_NONE,
    .grey_source = 1.f, .black_source = -16.f, .dynamic_range = 20.f, .output_power = 1.f,
    .saturation = 1.f, .spline = { .latitude_max = 1.f, .M2[2] = 1.f }
  };
  dt_dev_pixelpipe_iop_t piece = { .pipe = &pipe, .data = &data };
  Testimg *const ti = testimg_gen_rgb_space(TESTIMG_STD_WIDTH);
  const dt_iop_roi_t roi = { 3, 9, ti->width, ti->height, 1.f };
  Testimg *const output = testimg_alloc(ti->width, ti->height);

  // with an identity spline the output is the saturation adjustment in log space
  // these samples span [.05, .8], well away from either end of the curve
  for(int neutral = 0; neutral <= 1; neutral++)
  {
    data.sigma_toe = data.sigma_shoulder = neutral ? 1.f : 1e-6f;
    _render(&piece, ti->pixels, output->pixels, &roi, &roi);
    for_testimg_pixels_p_xy(ti)
    {
      float rgb[3];
      for(int c = 0; c < 3; c++) rgb[c] = (log2f(p[c]) + 16.f) / 20.f;
      const float y_value = .2126f * rgb[0] + .7152f * rgb[1] + .0722f * rgb[2];
      const float *const actual = get_pixel(output, x, y);
      for(int c = 0; c < 3; c++) assert_float_equal(actual[c], neutral ? y_value : rgb[c], E);
    }
  }
  data.version = DT_FILMIC_COLORSCIENCE_V3;
  data.saturation = -.8f;
  _render(&piece, ti->pixels, output->pixels, &roi, &roi);
  for_testimg_pixels_p_xy(output)
    for(int c = 0; c < 3; c++) assert_float_equal(p[c], 0.f, E);

  testimg_free(output);
  testimg_free(ti);
}

static void test_reconstruction_window(void **state)
{
  const dt_iop_roi_t roi = { 3, 9, 11, 1, 1.f };
  const dt_iop_roi_t window = { 3, 9, 1, 1, 1.f };
  dt_dev_pixelpipe_t pipe = { .type = DT_DEV_PIXELPIPE_FULL };
  dt_iop_filmicrgb_data_t data = {
    .version = DT_FILMIC_COLORSCIENCE_V1, .preserve_color = DT_FILMIC_METHOD_NONE,
    .grey_source = 1.f, .black_source = -16.f, .dynamic_range = 20.f, .output_power = 1.f,
    .saturation = 1.f, .sigma_toe = 1e-6f, .sigma_shoulder = 1e-6f,
    .spline = { .latitude_max = 1.f, .M2[2] = 1.f },
    .enable_highlight_reconstruction = TRUE, .high_quality_reconstruction = 1,
    .reconstruct_threshold = 1.5f, .normalize = 8.f, .reconstruct_feather = 12.f,
    .reconstruct_bloom_vs_details = 1.f
  };
  dt_dev_pixelpipe_iop_t piece = {
    .pipe = &pipe, .data = &data, .iscale = 1.f, .buf_in = roi, .processed_roi_in = roi
  };
  float in[11][4] = { 0 }, out[4];
  in[0][3] = .375f;
  for(int i = 0; i < 9; i++) in[i][0] = 2.f;
  _render(&piece, in, out, &roi, &window);
  assert_float_equal(out[0], .85f, E);
  assert_float_equal(out[1], NORM_MIN, E);
  assert_float_equal(out[2], NORM_MIN, E);
  assert_float_equal(out[3], .375f, E);

  // the tenth clipped pixel is outside the window. At the constant left edge
  // the mask blends 16/17 of the RGB mean (2/3) into the source
  in[9][0] = 2.f;
  _render(&piece, in, out, &roi, &window);
  assert_float_equal(out[0], (log2f(38.f / 51.f) + 16.f) / 20.f, E);
  assert_float_equal(out[1], (log2f(32.f / 51.f) + 16.f) / 20.f, E);
  assert_float_equal(out[2], out[1], E);
  assert_float_equal(out[3], .375f, E);
}

/*
 * MAIN FUNCTION
 */
int main(int argc, char* argv[])
{
  const struct CMUnitTest tests[] = {
    cmocka_unit_test(test_name),
    cmocka_unit_test(test_default_group),
    cmocka_unit_test(test_mask_without_reconstruction),
    cmocka_unit_test(test_clamp_simd),
    cmocka_unit_test(test_pixel_rgb_norm_power),
    cmocka_unit_test(test_get_pixel_norm),
    cmocka_unit_test(test_log_tonemapping_v2),
    cmocka_unit_test(test_filmic_spline),
    cmocka_unit_test(test_filmic_desaturate_v1),
    cmocka_unit_test(test_linear_saturation),
    cmocka_unit_test(test_reconstruction_window)
  };

  TR_DEBUG("epsilon = %e", E);

  return cmocka_run_group_tests(tests, NULL, NULL);
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

