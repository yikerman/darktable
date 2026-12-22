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
#include "common/color_picker.h"
#include "common/dng_opcode.h"
#include "common/histogram.h"
#include "common/interpolation.h"
#include "common/iop_profile.h"
#include "common/math.h"
#include "common/spektra_sim.h"
#include "control/conf.h"
#include "develop/blend.h"
#include "develop/imageop_math.h"
#include "develop/pixelpipe.h"
#include "halide/filters.h"
#include "halide/trc.h"

#ifdef _WIN32
#include "win/main_wrapper.h"
#endif

enum { W = 41, H = 23 };
static float input[4 * W * H] DT_ALIGNED_ARRAY;
static float reference[4 * W * H] DT_ALIGNED_ARRAY;
static dt_develop_t dev;
static dt_dev_pixelpipe_t pipe_data;
static const dt_halide_backend_t *backend;
static int calls, device_calls, producer_calls;
static gboolean fail_device;
static uint64_t producer_device;

static int _host_tile(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  assert_false(dt_halide_on_device(call->backend));
  assert_int_equal(call->input->dim[0].min, 17);
  assert_int_equal(call->input->dim[1].min, 11);
  assert_int_equal(call->input->dim[0].extent, 2);
  assert_int_equal(call->output->dim[0].min, 18);
  assert_int_equal(call->output->dim[0].extent, 1);
  return piece->module->process_halide(piece, call);
}

static int _trace_producer(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  producer_calls++;
  if((piece->plan.previous || piece->processed_roi_in.scale != 1.f) && dt_halide_on_device(call->backend))
  {
    assert_null(call->input->host);
    assert_true(call->input->device);
    assert_true(call->input->flags & halide_buffer_flag_device_dirty);
  }
  const int err = piece->module->process_halide(piece, call);
  producer_device = call->output->device;
  return err;
}

static int _trace_tone(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  const dt_develop_blend_params_t *const blend = piece->plan.previous->blendop_data;
  calls++;
  if(dt_halide_on_device(call->backend))
  {
    device_calls++;
    assert_null(call->input->host);
    assert_true(call->input->device);
    assert_true(call->input->flags & halide_buffer_flag_device_dirty);
    // blending consumes the unblended result before handing a new image to the next kernel
    if(blend->mask_mode == DEVELOP_MASK_DISABLED)
      assert_int_equal(call->input->device, producer_device);
    else
      assert_int_not_equal(call->input->device, producer_device);
    if(fail_device) return -1;
  }
  return piece->module->process_halide(piece, call);
}

static dt_iop_module_t *_add(const char *op, const int order)
{
  dt_iop_module_t *const m = calloc(1, sizeof(*m));
  assert_false(dt_iop_load_module_by_so(m, dt_iop_get_module_so(op), &dev));
  dt_iop_load_default_params(m);
  m->enabled = TRUE;
  m->iop_order = order;
  dev.iop = g_list_append(dev.iop, m);
  return m;
}

static const float *_render(dt_dev_pixelpipe_t *pipe, const dt_iop_roi_t r)
{
  const int gpu = dt_halide_on_device(darktable.compute_backend);
  calls = device_calls = 0;
  assert_false(dt_dev_pixelpipe_process(pipe, &dev, r.x, r.y, r.width, r.height, r.scale));
  dt_atomic_set_int(&pipe->shutdown, DT_DEV_PIXELPIPE_STOP_NO);
  assert_int_equal(device_calls, gpu);
  assert_int_equal(calls, 1 + (gpu && fail_device));
  return pipe->backbuf;
}

static void _compare(dt_dev_pixelpipe_t *pipe, dt_iop_module_t *exposure, dt_iop_module_t *sigmoid)
{
  const dt_iop_roi_t windows[] = {
    { 0, 0, W, H, 1.f }, { 5, 3, 33, 17, 1.f }, { W - 1, H - 1, 1, 1, 1.f }
  };
  dt_dev_publish_edit(&dev, exposure);
  dt_dev_publish_edit(&dev, sigmoid);
  dt_dev_pixelpipe_change(pipe, &dev);
  darktable.compute_backend = dt_halide_backend("cpu");
  memcpy(reference, _render(pipe, windows[0]), sizeof(reference));
  const float maximum = pipe->backbuf_dsc.processed_maximum[0];
  darktable.compute_backend = backend;
  for(size_t k = 0; k < G_N_ELEMENTS(windows); k++)
  {
    const dt_iop_roi_t r = windows[k];
    const float *const out = _render(pipe, r);
    assert_float_equal(pipe->backbuf_dsc.processed_maximum[0], maximum, 0.f);
    for(int y = 0; y < r.height; y++)
      for(int x = 0; x < r.width; x++)
      {
        const int src = 4 * ((r.y + y) * W + r.x + x);
        const int dst = 4 * (y * r.width + x);
        for_four_channels(c)
        {
          const float error = fabsf(out[dst + c] - reference[src + c]);
          if(!dt_isfinite(error) || error > (c == 3 ? 0.f : 2e-5f))
            fail_msg("pixel (%d,%d) channel %zu got %.9g, expected %.9g",
                     r.x + x, r.y + y, c, out[dst + c], reference[src + c]);
        }
        const float alpha = exposure->blend_params->mask_mode == DEVELOP_MASK_DISABLED
          ? (input[src + 3] - .125f) * 8.f : CLIP((input[src] - .125f) * 4.f);
        assert_float_equal(out[dst + 3], alpha, 0.f);
      }
  }
}

static int _setup(void **state)
{
  *state = darktable.develop;
  dt_dev_init(&dev, TRUE);
  dev.gui_attached = FALSE;
  darktable.develop = &dev;
  dev.image_storage.id = dt_test_catalog_image("mire1.cr2");
  dev.image_storage.buf_dsc = (dt_iop_buffer_dsc_t){
    .channels = 4, .datatype = TYPE_FLOAT, .cst = IOP_CS_RGB
  };
  // the Cartesian product includes tied channels, black, mixed signs and HDR
  const float levels[] = { -.5f, 0.f, .125f, .12500001f, .15f, .25f, .5f, 1.f, 32.f };
  const int n = G_N_ELEMENTS(levels);
  for(int i = 0; i < W * H; i++)
  {
    input[4*i] = levels[i % n];
    input[4*i+1] = levels[i / n % n];
    input[4*i+2] = levels[i / (n*n) % n];
    input[4*i+3] = (i % 31) / 32.f;
  }

  dt_dev_pixelpipe_t *const pipe = &pipe_data;
  assert_true(dt_dev_pixelpipe_init_export(pipe, W, H, IMAGEIO_FLOAT, FALSE));
  dt_dev_pixelpipe_set_input(pipe, &dev, input, W, H, 1.f);
  dt_ioppr_set_pipe_work_profile_info(&dev, pipe, DT_COLORSPACE_LIN_REC2020, "",
                                      INTENT_RELATIVE_COLORIMETRIC);
  pipe->input_profile_info = pipe->work_profile_info;
  return 0;
}

static int _teardown(void **state)
{
  dt_dev_pixelpipe_cleanup(&pipe_data);
  dt_dev_cleanup(&dev);
  darktable.develop = *state;
  return 0;
}

static void _mask_ramp(void **state)
{
  dt_develop_blend_params_t blend;
  dt_develop_blend_init_blend_parameters(&blend, DEVELOP_BLEND_CS_RGB_SCENE);
  const int ch = DEVELOP_BLENDIF_Jz_in;
  blend.blendif = 1u << ch;
  float *const knots = blend.blendif_parameters + 4 * ch;
  knots[0] = .125f;
  knots[1] = .15625f;
  knots[2] = .9375f;
  knots[3] = 1.f;
  float limits[DEVELOP_BLENDIF_SIZE * DEVELOP_BLENDIF_PARAMETER_ITEMS];
  dt_develop_blendif_process_parameters(limits, &blend);

  // a change of units must preserve both full opacity transitions
  const float *const p = limits + DEVELOP_BLENDIF_PARAMETER_ITEMS * ch;
  assert_float_equal((p[1] - p[0]) * p[4], 1.f, 1e-6f);
  assert_float_equal((p[3] - p[2]) * p[5], 1.f, 1e-6f);
}

// a fixed x/(1+x) curve isolates the pixel math from the host's numerical
// slope estimate. The resulting values are independent of compiler contraction
static void _fixed_curve(void **state)
{
  float pixels[] DT_ALIGNED_ARRAY = { 1.f, 2.f, 5.f, .75f, 0.f, 1.f, 3.f, .25f };
  float result[8] DT_ALIGNED_ARRAY;
  halide_dimension_t dims[] = { { 0, 2, 4, 0 }, { 0, 1, 8, 0 }, { 0, 4, 1, 0 } };
  halide_buffer_t in = { .type = { .code = halide_type_float, .bits = 32 },
                         .dim = dims, .dimensions = 3, .host = (uint8_t *)pixels,
                         .flags = halide_buffer_flag_host_dirty };
  halide_buffer_t out = { .type = in.type, .dim = dims, .dimensions = 3, .host = (uint8_t *)result };
  const dt_colormatrix_t identity = { { 1 }, { 0, 1 }, { 0, 0, 1 } };
  const dt_colormatrix_t rotate = { { 0, 0, 1 }, { 1 }, { 0, 1 } };

  // (2,5,1) maps to (2/3,5/6,1/2). With full hue preservation the
  // middle channel is 1/4 of the way across a triplet of total energy 71/36
  assert_int_equal(backend->sigmoid_channels(
    &in, 1.f, 1.f, 0.f, 1.f, 1.f, 1.f,
    DT_HALIDE_MATRIX(rotate), DT_HALIDE_MATRIX(identity), DT_HALIDE_MATRIX(identity), &out), 0);
  assert_int_equal(halide_copy_to_host(NULL, &out), 0);
  assert_float_equal(result[0], 17.f / 28.f, 2e-5f);
  assert_float_equal(result[1], 5.f / 6.f, 2e-5f);
  assert_float_equal(result[2], 67.f / 126.f, 2e-5f);
  assert_float_equal(result[3], .75f, 0.f);

  // (0,1,3) has mapped mean 4/7. At full chroma the largest channel
  // reaches white, up to the epsilon used at the gamut boundary
  assert_int_equal(backend->sigmoid_ratio(&in, 1.f, 1.f, 0.f, 1.f, 1.f, 0.f, &out), 0);
  assert_int_equal(halide_copy_to_host(NULL, &out), 0);
  assert_float_equal(result[4], 8.f / 35.f, 2e-5f);
  assert_float_equal(result[5], 17.f / 35.f, 2e-5f);
  assert_float_equal(result[6], 1.f, 2e-5f);
  assert_float_equal(result[7], .25f, 0.f);
  halide_device_free(NULL, &in);
  halide_device_free(NULL, &out);
}

static void _zero_endpoint(void **state)
{
  const float x[] = { .7f, .8f, .9f, 1.f };
  const float y[] = { .3f, .2f, .1f, 0.f };
  float fit[3];
  dt_iop_estimate_exp(x, y, 4, fit);
  assert_true(dt_isfinite(fit[2]));

  float pixels[] = { .5f, 1.f, 2.f, .75f }, result[4];
  const dt_iop_roi_t roi = { .width = 1, .height = 1, .scale = 1.f };
  float *const samples = dt_calloc_align_float(65536);
  samples[32768] = .5f;
  dt_halide_buffer_t *const table = dt_halide_table(samples, 65536);
  const dt_iop_buffer_dsc_t rgba = { .channels = 4, .datatype = TYPE_FLOAT };
  dt_halide_buffer_t *const src = dt_halide_wrap(&roi, pixels, &rgba);
  dt_halide_buffer_t dst;
  dt_halide_bind(&dst, &roi, result);
  assert_int_equal(backend->rgbcurve_linked(&src->buffer, &table->buffer,
                                           fit[0], fit[1], fit[2], &dst.buffer), 0);
  assert_int_equal(halide_copy_to_host(NULL, &dst.buffer), 0);
  assert_float_equal(result[0], .5f, 0.f);
  assert_float_equal(result[1], 0.f, 0.f);
  assert_float_equal(result[2], 0.f, 0.f);
  halide_device_free(NULL, &dst.buffer);
  dt_halide_free(src);
  dt_halide_free(table);
  dt_free_align(samples);
}

static void _lowpass_black(void **state)
{
  // the first sample clips to black, the other retains its color
  float pixels[] = { -1.f, 23.f, -40.f, .75f, 50.f, 23.f, -40.f, .25f }, result[8];
  const dt_iop_roi_t roi = { 0, 0, 2, 1, 1.f };
  dt_halide_buffer_t src, dst;
  dt_halide_bind(&src, &roi, pixels);
  dt_halide_bind(&dst, &roi, result);
  src.buffer.flags = halide_buffer_flag_host_dirty;
  float *const samples = dt_calloc_align_float(65536);
  samples[32768] = 50.f;
  dt_halide_buffer_t *const table = dt_halide_table(samples, 65536);
  assert_int_equal(backend->lowpass(&src.buffer, &src.buffer, &table->buffer, 1.f, 100.f, 1.f,
                                    &table->buffer, 1.f, 100.f, 1.f, 1.f, TRUE, &dst.buffer), 0);
  assert_int_equal(halide_copy_to_host(NULL, &dst.buffer), 0);
  for(int c = 0; c < 8; ++c)
    assert_float_equal(result[c], c < 3 ? 0.f : pixels[c], 0.f);
  halide_device_free(NULL, &src.buffer);
  halide_device_free(NULL, &dst.buffer);
  dt_halide_free(table);
  dt_free_align(samples);
}

static void _lut3d(void **state)
{
  // samples in the first cell represent the products rg, gb and br
  float table[11][11][11][3] = { 0 };
  table[0][1][1][0] = table[1][1][0][1] = table[1][0][1][2] = 1.f;
  for(int i = 0; i < 3; i++) table[1][1][1][i] = table[10][10][10][i] = 1.f;
  // at (5,3,10) the red and green fractions tie at zero. The pyramid
  // rule uses the blue axis and reads the corner at (6,4,10)
  table[10][4][6][0] = 1.f;
  halide_dimension_t shape[] = { { 0, 3, 1, 0 }, { 0, 11, 3, 0 }, { 0, 11, 33, 0 }, { 0, 11, 363, 0 } };
  halide_buffer_t cube = { .host = (uint8_t *)table, .type = { .code = halide_type_float, .bits = 32 },
                           .dimensions = 4, .dim = shape, .flags = halide_buffer_flag_host_dirty };
  float pixels[] = { .025f, .075f, .05f, .875f, .5f, .3f, 1.f, .75f,
                     1.f, 2.f, 1.f, .375f, -1.f, 0.f, 0.f, .125f };
  float result[16];
  const dt_iop_roi_t roi = { 17, 11, 4, 1, 1.f };
  dt_halide_buffer_t src, dst;
  dt_halide_bind(&src, &roi, pixels);
  dt_halide_bind(&dst, &roi, result);
  src.buffer.flags = halide_buffer_flag_host_dirty;
  const dt_colormatrix_t identity = { { 1 }, { 0, 1 }, { 0, 0, 1 } };
  const float expected[][3] = { { .25f, .5f, .25f }, { .1875f, .375f, .125f }, { .25f, .375f, .25f } };
  for(int method = 0; method < G_N_ELEMENTS(expected); method++)
  {
    assert_int_equal(backend->lut3d(&src.buffer, &cube, method, DT_HALIDE_MATRIX(identity),
                                    DT_HALIDE_MATRIX(identity), &dst.buffer), 0);
    assert_int_equal(halide_copy_to_host(NULL, &dst.buffer), 0);
    for(int c = 0; c < 3; c++)
    {
      assert_float_equal(result[c], expected[method][c], 1e-6f);
      assert_float_equal(result[8 + c], 1.f, 1e-6f);
      assert_float_equal(result[12 + c], 0.f, 1e-6f);
    }
    assert_float_equal(result[4], method == 2 ? 1.f : 0.f, 1e-6f);
    for(int i = 3; i < 16; i += 4) assert_float_equal(result[i], pixels[i], 0.f);
  }
  halide_device_free(NULL, &cube);
  halide_device_free(NULL, &src.buffer);
  halide_device_free(NULL, &dst.buffer);
}

static void _scene_hue(void **state)
{
  // D65 XYZ on opposite sides of the hue wrap, hz = 0.0000153 and 0.999974
  float pixels[] = { .4221632481f, .347114861f, .4014578462f, 1.f,
                     .4763135612f, .4310897589f, .4862884581f, 1.f };
  const dt_colormatrix_t identity = { { 1 }, { 0, 1 }, { 0, 0, 1 } };
  const dt_iop_roi_t roi = { 0, 0, 2, 1, 1.f };
  float mask[] = { 1.f, 1.f }, result[8];
  dt_halide_buffer_t src, plane, dst;
  dt_halide_bind(&src, &roi, pixels);
  dt_halide_bind_channels(&plane, &roi, mask, 1);
  dt_halide_bind(&dst, &roi, result);
  src.buffer.flags = plane.buffer.flags = halide_buffer_flag_host_dirty;
  assert_int_equal(backend->blend_channel_rgb(&src.buffer, &src.buffer, &plane.buffer,
                                             DEVELOP_BLENDIF_hz_in, TRUE, 1.f, 0.f, 0.f, 1.f, 0.f,
                                             DT_HALIDE_MATRIX(identity), TRUE, &dst.buffer), 0);
  assert_int_equal(halide_copy_to_host(NULL, &dst.buffer), 0);
  assert_float_equal(result[0], 0.f, 1e-3f);
  assert_float_equal(result[4], 1.f, 1e-3f);
  halide_device_free(NULL, &src.buffer);
  halide_device_free(NULL, &plane.buffer);
  halide_device_free(NULL, &dst.buffer);
}

static void _raw_markers(void **state)
{
  const dt_iop_roi_t raw = { 0, 0, 2, 2, 1.f }, view = { 7, 9, 5, 1, .5f };
  const dt_iop_buffer_dsc_t format = { .channels = 1, .datatype = TYPE_UINT16 };
  uint16_t samples[] = { 1023, 1022, 2048, 4095 }, codes[5];
  float coords[] = { 0, 0, 1, 0, 1, 1, 0, 1, 2, 1 };
  dt_halide_buffer_t sensor, points, mask;
  dt_halide_bind_image(&sensor, &raw, samples, &format);
  dt_halide_bind_channels(&points, &view, coords, 2);
  dt_halide_bind_image(&mask, &view, codes, &format);
  assert_int_equal(dt_halide_backend(NULL)->raw_clipping(&sensor.buffer, &points.buffer, 0x94949494u,
                                                        0, 0, 0, 1023, &mask.buffer), 0);
  const uint16_t expected[] = { 1, 0, 3, 2, 0 };
  assert_memory_equal(codes, expected, sizeof(codes));

  // show the clipped channel in the original CFA, preserving unmarked values and alpha
  dt_aligned_pixel_t pixels[5], marked[5];
  for(int k = 0; k < 5; k++)
    for_four_channels(c) pixels[k][c] = .25f * (1+c);
  dt_halide_buffer_t source, output;
  dt_halide_bind(&source, &view, pixels);
  dt_halide_bind(&output, &view, marked);
  mask.buffer.flags = source.buffer.flags = halide_buffer_flag_host_dirty;
  assert_int_equal(backend->rawoverexposed(&source.buffer, &mask.buffer, 1.f, 0.f, 0.f, 0.f, 1.f, 0.f,
                                           0.f, 0.f, 1.f, 0.f, 0.f, 0.f, TRUE, &output.buffer), 0);
  assert_int_equal(halide_copy_to_host(NULL, &output.buffer), 0);
  for(int k = 0; k < 5; k++)
    for_four_channels(c)
      assert_float_equal(marked[k][c], expected[k] == c+1 ? 0.f : pixels[k][c], 0.f);
  halide_device_free(NULL, &output.buffer);
  halide_device_free(NULL, &mask.buffer);
  halide_device_free(NULL, &source.buffer);
}

static void _raw_correction(void **state)
{
  enum { N = 25 };
  const dt_iop_roi_t sensor = { 0, 0, N, N, 1.f }, padded = { -4, -4, N+8, N+8, 1.f };
  const dt_iop_roi_t grid = { 0, 0, 1, 1, 1.f };
  const uint32_t filters = 0x94949494;
  float raw[N][N], residual[N+8][N+8], stats[12];
  for(int y = 0; y < N; y++)
    for(int x = 0; x < N; x++)
    {
      const float rb = .5f + ((x & 1) ? x-y : y-x) / 128.f;
      raw[y][x] = x >= 17 && y >= 17 ? 1.f : ((x+y) & 1) ? .75f : rb;
    }
  // one darker neighbor gives strictly negative green minus red, even when green rounds to 1
  raw[20][19] = .5f;
  dt_halide_buffer_t src, diff, sums;
  dt_halide_bind_channels(&src, &sensor, raw, 1);
  dt_halide_bind_channels(&diff, &padded, residual, 1);
  dt_halide_bind_channels(&sums, &grid, stats, 12);
  src.buffer.flags = halide_buffer_flag_host_dirty;
  assert_int_equal(backend->cacorrect_analyze(&src.buffer, filters, 1.f, &diff.buffer, &sums.buffer), 0);
  assert_int_equal(halide_copy_to_host(NULL, &diff.buffer), 0);
  assert_true(residual[20+4][20+4] < 0.f);

  // opposite shifts of two affine ramps both raise the diagonal by 6/128
  float shifts[] = { -2.5f, 3.5f, 2.5f, -3.5f }, result[N][N];
  dt_halide_buffer_t field, dst;
  dt_halide_bind(&field, &grid, shifts);
  dt_halide_bind_channels(&dst, &sensor, result, 1);
  field.buffer.flags = halide_buffer_flag_host_dirty;
  assert_int_equal(backend->cacorrect_apply(&src.buffer, &diff.buffer, &field.buffer, filters, 1.f,
                                           &dst.buffer), 0);
  assert_int_equal(halide_copy_to_host(NULL, &dst.buffer), 0);
  assert_float_equal(result[8][8], .5f + 6.f/128.f, 1e-6f);
  assert_float_equal(result[9][9], .5f + 6.f/128.f, 1e-6f);
  // the bottom row maps to (4.5, 26.5), reflected to (4.5, 21.5)
  assert_float_equal(result[24][8], .5f + 17.f/128.f, 1e-6f);
  halide_device_free(NULL, &dst.buffer);
  halide_device_free(NULL, &field.buffer);
  halide_device_free(NULL, &sums.buffer);
  halide_device_free(NULL, &diff.buffer);
  halide_device_free(NULL, &src.buffer);
}

static void _raw_sites(void **state)
{
  // a scaled crop can change the sample offset without changing black-level parity
  const dt_iop_roi_t in = { 7, 13, 8, 6, .5f }, out = { 7, 13, 5, 4, .5f };
  uint16_t raw[48];
  for(int i = 0; i < 48; ++i) raw[i] = i * 1000;
  const dt_iop_buffer_dsc_t format = { .channels = 1, .datatype = TYPE_UINT16 };
  dt_halide_buffer_t *const src = dt_halide_wrap(&in, raw, &format);
  dt_halide_buffer_t *const normalized = dt_halide_alloc_channels(backend, &out, 1);
  assert_non_null(normalized);
  assert_int_equal(backend->rawprepare_u16(&src->buffer, 2, 1, 3, 2, 8000.f, 9000.f, 10000.f, 11000.f,
                                           12000.f, 11000.f, 10000.f, 9000.f, &normalized->buffer), 0);
  dt_halide_buffer_t map[4], result;
  float gains[4][4], pixels[20];
  const dt_iop_roi_t size = { .width = 2, .height = 2 };
  for(int i = 0; i < 4; ++i)
  {
    for(int k = 0; k < 4; ++k) gains[i][k] = 1.f + i + (k % 2) + 2 * (k / 2);
    dt_halide_bind_channels(&map[i], &size, gains[i], 1);
    map[i].buffer.flags = halide_buffer_flag_host_dirty;
  }
  dt_halide_bind_channels(&result, &out, pixels, 1);
  assert_int_equal(backend->rawprepare_gain(&normalized->buffer, &map[0].buffer, &map[1].buffer,
                                            &map[2].buffer, &map[3].buffer, 2, 1, 3, 2,
                                            16.f, 32.f, 0.f, 0.f, 1.f, 1.f, &result.buffer), 0);
  assert_int_equal(halide_copy_to_host(NULL, &result.buffer), 0);
  for(int y = 0; y < out.height; ++y)
    for(int x = 0; x < out.width; ++x)
    {
      const int id = ((x + 10) % 2) + 2 * ((y + 15) % 2);
      const float black = 8000.f + 1000.f * id;
      const float value = (raw[(y + 1) * in.width + x + 2] - black) / (20000.f - black);
      const float gain = 1.f + id + (x + 9) / 16.f + (y + 14) / 16.f;
      assert_float_equal(pixels[y * out.width + x], value * gain, 3e-6f);
    }
  for(int i = 0; i < 4; ++i) halide_device_free(NULL, &map[i].buffer);
  halide_device_free(NULL, &result.buffer);
  dt_halide_free(normalized);
  dt_halide_free(src);
}

static void _gain_map_views(void **state)
{
  // one 2x2 plane with unit spacing and a constant gain of two, in DNG byte order
  uint32_t opcode[] = {
    1, 9, 0, 0, 92, 0, 0, 4, 4, 0, 3, 1, 1, 2, 2,
    0x3ff00000, 0, 0x3ff00000, 0, 0, 0, 0, 0, 1,
    0x40000000, 0x40000000, 0x40000000, 0x40000000
  };
  for(size_t i = 0; i < G_N_ELEMENTS(opcode); i++) opcode[i] = GUINT32_TO_BE(opcode[i]);
  dt_image_t image = { .width = 4, .height = 4, .p_width = 4, .p_height = 4 };
  dt_dng_opcode_process_opcode_list_3((uint8_t *)opcode, sizeof(opcode), &image);
  assert_non_null(image.dng_gain_maps_opcode3);

  dt_dng_gain_t full = { 0 }, preview = { 0 };
  dt_dng_bind_gain(&full, image.dng_gain_maps_opcode3->data);
  dt_dng_bind_gain(&preview, image.dng_gain_maps_opcode3->data);
  dt_halide_buffer_t *const samples = full.samples;
  dt_dng_bind_gain(&full, image.dng_gain_maps_opcode3->data);
  assert_ptr_equal(samples, full.samples);
  assert_ptr_equal(full.map, preview.map);
  assert_ptr_not_equal(full.samples, preview.samples);

  // a replacement with the same dimensions cannot change the retained input
  for(size_t i = G_N_ELEMENTS(opcode) - 4; i < G_N_ELEMENTS(opcode); i++)
    opcode[i] = GUINT32_TO_BE(0x40400000);
  dt_dng_opcode_process_opcode_list_3((uint8_t *)opcode, sizeof(opcode), &image);
  dt_dng_bind_gain(&preview, image.dng_gain_maps_opcode3->data);
  dt_dng_clear_gain_maps(&image);
  assert_int_not_equal(full.map->hash, preview.map->hash);

  const dt_iop_roi_t roi = { 1, 2, 1, 1, 1.f };
  float pixel[] = { .25f, .5f, 1.f, .75f }, out[4];
  dt_halide_buffer_t src, dst;
  dt_halide_bind(&src, &roi, pixel);
  dt_halide_bind(&dst, &roi, out);
  src.buffer.flags = halide_buffer_flag_host_dirty;
  const dt_halide_call_t call = { backend, &src.buffer, &dst.buffer };
  dt_dng_gain_t *const views[] = { &full, &full, &preview, &full };
  uint64_t device = 0;
  for(size_t i = 0; i < G_N_ELEMENTS(views); i++)
  {
    assert_int_equal(dt_dng_gain_map_apply_halide(views[i], &image, &call, 1.f, 2.f, 1.f), 0);
    assert_int_equal(halide_copy_to_host(NULL, &dst.buffer), 0);
    for_three_channels(c) assert_float_equal(out[c], pixel[c] * (views[i] == &preview ? 3.f : 2.f), 0.f);
    assert_float_equal(out[3], pixel[3], 0.f);
    if(dt_halide_on_device(backend))
    {
      halide_buffer_t *const buffer = &views[i]->samples->buffer;
      assert_true(buffer->device);
      if(!i) device = buffer->device;
      if(i == 1)
      {
        assert_int_equal(buffer->device, device);
        dt_halide_release_device(full.samples);
        assert_true(buffer->flags & halide_buffer_flag_host_dirty);
      }
    }
  }
  dt_dng_bind_gain(&full, NULL);
  dt_dng_bind_gain(&preview, NULL);
  halide_device_free(NULL, &src.buffer);
  halide_device_free(NULL, &dst.buffer);
}

static void _picker(void **state)
{
  const dt_iop_roi_t roi = { 7, 11, 3, 2, 1.f };
  const dt_iop_buffer_dsc_t rgba = { .channels = 4, .datatype = TYPE_FLOAT };
  dt_aligned_pixel_t pixels[6] = { { 0.f, -1.f, 0.f }, { 1.f, 0.f, 0.f }, { 0.f, 0.f, 1.f } };
  dt_halide_buffer_t *const src = dt_halide_wrap(&roi, pixels, &rgba);
  dt_halide_buffer_t *const image = dt_halide_alloc(backend, &roi);
  assert_non_null(image);
  assert_int_equal(backend->reorient(&src->buffer, 0, 0, 0, 1, 1, &image->buffer), 0);
  lib_colorpicker_stats pick;
  const int corner[] = { 0, 0, 1, 1 };
  assert_int_equal(dt_color_picker_collect((dt_halide_call_t){ backend, &image->buffer }, &rgba, corner, TRUE,
                                           pick, IOP_CS_LAB, NULL), 0);
  // the repeated corner contributes 11/16 in each pass, its right neighbor 4/16 in x
  assert_float_equal(pick[DT_PICK_MEAN][1], -121.f / 256.f, 1e-6f);
  assert_float_equal(pick[DT_PICK_MEAN][0], 44.f / 256.f, 1e-6f);
  const int colors[] = { 1, 0, 3, 1 };
  assert_int_equal(dt_color_picker_collect((dt_halide_call_t){ backend, &image->buffer }, &rgba, colors, FALSE,
                                           pick, IOP_CS_HSL, NULL), 0);
  assert_float_equal(pick[DT_PICK_MEAN][0], 1.f / 3.f, 1e-6f);
  assert_float_equal(pick[DT_PICK_MIN][1], 1.f, 1e-6f);
  assert_float_equal(pick[DT_PICK_MAX][2], .5f, 1e-6f);
  if(dt_halide_on_device(backend)) assert_null(image->buffer.host);
  dt_halide_free(image);
  dt_halide_free(src);

  // RGGB at an odd origin starts with a blue pixel
  const dt_iop_buffer_dsc_t mosaic = { .channels = 1, .datatype = TYPE_FLOAT, .filters = 0x94949494 };
  float raw[] = { 1.f, 2.f, 3.f, 4.f, 5.f, 6.f };
  dt_halide_buffer_t *const plane = dt_halide_wrap(&roi, raw, &mosaic);
  const int whole[] = { 0, 0, 3, 2 };
  assert_int_equal(dt_color_picker_collect((dt_halide_call_t){ backend, &plane->buffer }, &mosaic, whole, FALSE,
                                           pick, IOP_CS_RAW, NULL), 0);
  assert_float_equal(pick[DT_PICK_MEAN][0], 5.f, 1e-6f);
  assert_float_equal(pick[DT_PICK_MEAN][1], 4.f, 1e-6f);
  assert_float_equal(pick[DT_PICK_MEAN][2], 2.f, 1e-6f);
  dt_halide_free(plane);
}

static void _histogram(void **state)
{
  const dt_iop_roi_t roi = { 7, 11, 2, 2, 1.f };
  const dt_iop_buffer_dsc_t rgba = { .channels = 4, .datatype = TYPE_FLOAT };
  dt_aligned_pixel_t lab[] = { { -1.f, -128.f, -128.f, 1.f }, { 0.f, -200.f, -200.f, .75f },
                               { 16.3279f, 0.f, 0.f, .5f }, { 150.f, 128.f, 128.f, .25f } };
  dt_halide_buffer_t *const src = dt_halide_wrap(&roi, lab, &rgba);
  dt_halide_buffer_t *const image = dt_halide_alloc(backend, &roi);
  assert_non_null(image);
  assert_int_equal(backend->reorient(&src->buffer, 0, 0, 0, 1, 1, &image->buffer), 0);
  dt_dev_histogram_stats_t stats = { 0 };
  uint32_t *bins = NULL, maximum[4];
  assert_int_equal(dt_histogram_collect((dt_halide_call_t){ backend, &image->buffer }, 16384, &stats, IOP_CS_LAB,
                                        IOP_CS_NONE, &bins, maximum, NULL), 0);
  assert_int_equal(stats.pixels, 4);
  assert_int_equal(bins[0], 2);
  // rounding the scale after multiplying would put 16.3279 in bin 2675
  assert_int_equal(bins[4 * 2674], 1);
  assert_int_equal(bins[4 * 16383], 1);
  const uint32_t expected[] = { 1, 2, 2, 0 };
  assert_memory_equal(maximum, expected, sizeof(expected));

  assert_int_equal(dt_histogram_collect((dt_halide_call_t){ backend, &image->buffer }, 256, &stats, IOP_CS_LAB,
                                        IOP_CS_LCH, &bins, maximum, NULL), 0);
  assert_int_equal(bins[4 * 255 + 2], 1);
  if(dt_halide_on_device(backend)) assert_null(image->buffer.host);
  dt_halide_free(image);
  dt_halide_free(src);

  uint16_t raw[] = { 3, 1, 1, 0 };
  const dt_iop_buffer_dsc_t mono = { .channels = 1, .datatype = TYPE_UINT16 };
  dt_halide_buffer_t *const mosaic = dt_halide_wrap(&roi, raw, &mono);
  assert_int_equal(dt_histogram_collect((dt_halide_call_t){ backend, &mosaic->buffer }, 4, &stats, IOP_CS_RAW,
                                        IOP_CS_NONE, &bins, maximum, NULL), 0);
  const uint32_t counts[] = { 1, 2, 0, 1 };
  assert_memory_equal(bins, counts, sizeof(counts));
  assert_int_equal(maximum[0], 2);
  dt_halide_free(mosaic);
  dt_free_align(bins);
}

static void _color_measurements(void **state)
{
  const dt_iop_roi_t roi = { 7, 11, 3, 2, 1.f };
  const dt_iop_buffer_dsc_t rgba = { .channels = 4, .datatype = TYPE_FLOAT };
  dt_aligned_pixel_t pixels[] = {
    { -.5f, 0.f, 0.f, 1.f }, { 1.f, 0.f, 0.f, .5f }, { 1.f, 1.01f, 1.f, 0.f },
    { 0.f, 0.f, 2.f, .5f }, { 2.f, 0.f, 0.f, .25f }, { -.25f, 0.f, 1.f, .75f }
  };
  dt_halide_buffer_t *const src = dt_halide_wrap(&roi, pixels, &rgba);
  dt_halide_buffer_t *const image = dt_halide_alloc(backend, &roi);
  assert_non_null(image);
  assert_int_equal(backend->reorient(&src->buffer, 0, 0, 0, 1, 1, &image->buffer), 0);

  // u = x - y selects diagonals. Centers exactly one unit away are excluded
  const float bounds[] = { 0, 3, 0, 2, 0, 1, 0, 3, 0, 2, 1, 1, 0, 3, 0, 2, 5, 1 };
  dt_halide_buffer_t *const boxes = dt_halide_table(bounds, G_N_ELEMENTS(bounds));
  dt_aligned_pixel_t patches[3];
  halide_dimension_t shape[] = { { 0, 4, 1, 0 }, { 0, 3, 4, 0 } };
  halide_buffer_t sums = { .host = (uint8_t *)patches, .type = { .code = halide_type_float, .bits = 32 },
                           .dimensions = 2, .dim = shape };
  int err = backend->checker_patches(&image->buffer, &boxes->buffer, 1, -1, 0, 0, 1, 0, 0, 0, 1, 1, 1, &sums);
  assert_int_equal(dt_halide_readback(err, &sums), 0);
  dt_halide_free(boxes);
  const dt_aligned_pixel_t expected[] = { { 1.5f, 0.f, 0.f, 2.f }, { .75f, 0.f, 1.f, 2.f }, { 0.f } };
  assert_memory_equal(patches, expected, sizeof(expected));

  const float white = Y_to_dt_UCS_L_star(1.f);
  dt_colormatrix_t to_xyz;
  dt_colormatrix_mul(to_xyz, sRGB_to_xyz_transposed, XYZ_D50_to_D65_CAT16_trans);
  float histogram[360], weights[360] = { 0.f };
  halide_dimension_t bins = { 0, 360, 1, 0 };
  halide_buffer_t result = { .host = (uint8_t *)histogram, .type = { .code = halide_type_float, .bits = 32 },
                             .dimensions = 1, .dim = &bins };
  err = backend->harmony_histogram(&image->buffer, DT_HALIDE_MATRIX(to_xyz), white, &result);
  assert_int_equal(dt_halide_readback(err, &result), 0);
  for(size_t k = 0; k < G_N_ELEMENTS(pixels); k++)
  {
    dt_aligned_pixel_t rgb, jch;
    for_four_channels(c) rgb[c] = fmaxf(pixels[k][c], 0.f);
    dt_ioppr_rgb_matrix_to_dt_UCS_JCH(rgb, jch, sRGB_to_xyz_transposed, white);
    if(jch[1] > .01f) weights[(int)((jch[2] + M_PI_F) / DT_2PI_F * 360) % 360] += jch[1];
  }
  for(int i = 0; i < 360; i++) assert_float_equal(histogram[i], weights[i], 1e-5f);
  if(dt_halide_on_device(backend)) assert_null(image->buffer.host);
  dt_halide_free(image);
  dt_halide_free(src);
}

static void _detail_plane(void **state)
{
  const dt_iop_roi_t roi = { 5, 11, 9, 5, 1.f };
  const dt_iop_buffer_dsc_t rgba = { .channels = 4, .datatype = TYPE_FLOAT };
  float pixels[9 * 5 * 4] DT_ALIGNED_ARRAY;
  for(int i = 0; i < 9 * 5; i++)
  {
    const float gray = (i % 9) * (i % 9);
    for(int c = 0; c < 4; c++) pixels[4*i+c] = (c + 1) * gray;
  }
  dt_dev_pixelpipe_iop_t piece = { .pipe = &pipe_data };
  piece.plan.format.temperature.enabled = TRUE;
  for(int c = 0; c < 3; c++) piece.plan.format.temperature.coeffs[c] = c + 1;
  dt_halide_buffer_t *const src = dt_halide_wrap(&roi, pixels, &rgba);
  dt_halide_buffer_t *const image = dt_halide_alloc(backend, &roi);
  assert_non_null(image);
  assert_int_equal(backend->reorient(&src->buffer, 0, 0, 0, 1, 1, &image->buffer), 0);
  const dt_halide_call_t call = { backend, &image->buffer, NULL };
  assert_int_equal(dt_dev_write_scharr_mask_halide(&piece, &call, &roi, TRUE), 0);
  if(dt_halide_on_device(backend)) assert_null(image->buffer.host);
  if(dt_halide_on_device(backend)) assert_null(pipe_data.scharr.data->buffer.host);
  const float *const gradient = dt_halide_host(pipe_data.scharr.data);
  assert_non_null(gradient);
  assert_ptr_equal(dt_halide_host(pipe_data.scharr.data), gradient);
  // after undoing white balance and taking the square root this is a unit ramp
  for(int k = 0; k < 9 * 5; k++)
    assert_float_equal(gradient[k], 2.f * 256.f / (255.f * 16.f), 1e-6f);
  dt_halide_free(image);
  dt_halide_free(src);
}

static void _curve_bindings(void **state)
{
  GSList *tables = NULL;
  const float red[] = { 0.f, .25f, 1.f }, green[] = { 0.f, .25f, 1.f }, blue[] = { -1.f, 0.f, 0.f };
  const dt_halide_trc_t a = dt_halide_bind_trc(&tables, red, green, blue, 3);
  const dt_halide_trc_t b = dt_halide_bind_trc(&tables, red, green, blue, 3);
  assert_ptr_equal(a.lut[0], a.lut[1]);
  assert_int_equal(a.lut[2]->shape[0].extent, 2);
  for(int i = 0; i < 3; ++i) assert_ptr_equal(a.lut[i], b.lut[i]);
  assert_int_equal(g_slist_length(tables), 2);
  dt_halide_clear_tables(&tables);
  assert_null(tables);
}

static void _coefficients(void **state)
{
  dt_halide_arguments_t args = { 0 };
  const dt_halide_call_t call = { .backend = backend, .arguments = &args };
  float values[] = { .1f, .5f, .9f };
  dt_halide_buffer_t *const original = dt_halide_coefficients(&call, values, 3);
  args.used = 0;
  dt_halide_buffer_t *const again = dt_halide_coefficients(&call, values, 3);
  assert_ptr_equal(again, original);
  values[1] = .3f;
  args.used = 0;
  dt_halide_buffer_t *const changed = dt_halide_coefficients(&call, values, 3);
  assert_ptr_not_equal(changed, original);
  assert_float_equal(original->storage[1], .5f, 0.f);
  assert_float_equal(changed->storage[1], .3f, 0.f);
  args.used = 0;
  dt_halide_buffer_t *const shorter = dt_halide_coefficients(&call, values, 2);
  assert_int_equal(shorter->shape[0].extent, 2);
  assert_int_equal(args.values->len, 1);
  g_ptr_array_unref(args.values);
  dt_halide_free(original);
  dt_halide_free(again);
  dt_halide_free(changed);
  dt_halide_free(shorter);
}

static void _sample_storage(void **state)
{
  const dt_iop_roi_t roi = { 13, 7, 3, 2, 1.f };
  const dt_iop_buffer_dsc_t raw = { .channels = 1, .datatype = TYPE_UINT16 };
  uint16_t mosaic[6] = { 0, 1, 2, 3, 4, UINT16_MAX };
  dt_halide_buffer_t *const image = dt_halide_wrap(&roi, mosaic, &raw);
  assert_int_equal(image->buffer.type.bits, 16);
  assert_int_equal(image->buffer.type.code, halide_type_uint);
  assert_int_equal(image->shape[1].stride, 3);
  assert_int_equal(image->shape[2].extent, 1);
  const dt_iop_roi_t window = { 14, 7, 3, 3, 1.f };
  dt_halide_buffer_t *const crop = dt_halide_alloc_image(backend, &window, &raw);
  assert_non_null(crop);
  assert_int_equal(backend->copy_window_u16(&image->buffer, 0, 0, &crop->buffer), 0);
  const uint16_t samples[] = { 1, 2, 0, 4, UINT16_MAX, 0, 0, 0, 0 };
  assert_memory_equal(dt_halide_host(crop), samples, sizeof(samples));
  dt_halide_free(crop);
  dt_halide_free(image);
  assert_int_equal(mosaic[5], UINT16_MAX);

  float pixels[6] = { 0.f, 1.f, 2.f, 3.f, 4.f, 5.f }, result[6];
  dt_halide_buffer_t src, dst;
  dt_halide_bind_channels(&src, &roi, pixels, 1);
  dt_halide_bind_channels(&dst, &roi, result, 1);
  src.buffer.flags = halide_buffer_flag_host_dirty;
  dt_halide_buffer_t *const scratch = dt_halide_alloc_channels(backend, &roi, 1);
  assert_non_null(scratch);
  assert_int_equal(backend->reorient(&src.buffer, 0, roi.width - 1, 0, -1, 1, &scratch->buffer), 0);
  dt_halide_release_unused();
  if(dt_halide_on_device(backend)) assert_null(scratch->buffer.host);
  assert_int_equal(backend->reorient(&scratch->buffer, 0, roi.width - 1, 0, -1, 1, &dst.buffer), 0);
  assert_int_equal(halide_copy_to_host(NULL, &dst.buffer), 0);
  assert_memory_equal(pixels, result, sizeof(pixels));
  dt_halide_free(scratch);
  halide_device_free(NULL, &src.buffer);
  halide_device_free(NULL, &dst.buffer);
}

static void _gaussian_window(void **state)
{
  const dt_iop_roi_t grid = { 17, 29, W, H, 1.f };
  const dt_iop_roi_t column = { grid.x + W - 2, grid.y + 2, 1, H - 5, 1.f };
  float pixels[4 * W * H] DT_ALIGNED_ARRAY;
  float full[4 * W * H] DT_ALIGNED_ARRAY;
  float strip[4 * H] DT_ALIGNED_ARRAY;
  for(size_t i = 0; i < G_N_ELEMENTS(pixels); i++) pixels[i] = (i % 103) / 103.f;
  const dt_halide_gaussian_t g = dt_halide_gaussian(3.f, DT_IOP_GAUSSIAN_ZERO);
  dt_halide_buffer_t src, dst;
  dt_halide_bind(&src, &grid, pixels);
  src.buffer.flags = halide_buffer_flag_host_dirty;
  for(int i = 0; i < 2; i++)
  {
    dt_halide_bind(&dst, i ? &column : &grid, i ? strip : full);
    assert_int_equal(backend->gaussian_lab(&src.buffer, DT_HALIDE_GAUSSIAN(g), TRUE, &dst.buffer), 0);
    assert_int_equal(dt_halide_readback(0, &dst.buffer), 0);
  }
  halide_device_free(NULL, &src.buffer);
  for(int y = 0; y < column.height; y++)
    for_four_channels(c)
      assert_float_equal(strip[4*y+c], full[4*((y+2)*W+W-2)+c], 1e-5f);
}

static void _orient_windows(void **state)
{
  const dt_iop_roi_t in = { 17, 29, 5, 3, 1.f };
  float pixels[4 * 5 * 3] DT_ALIGNED_ARRAY;
  float result[4 * 5 * 3] DT_ALIGNED_ARRAY;
  for(size_t i = 0; i < G_N_ELEMENTS(pixels); i++) pixels[i] = i + 1;
  for(int channels = 1; channels <= 4; channels += 3)
    for(int flags = 0; flags < 8; flags++)
    {
      const int swap = flags & ORIENTATION_SWAP_XY;
      const int mx = flags & ORIENTATION_FLIP_X, my = flags & ORIENTATION_FLIP_Y;
      const dt_iop_roi_t out = { 3, 7, swap ? in.height : in.width, swap ? in.width : in.height, 1.f };
      dt_halide_buffer_t src, dst;
      dt_halide_bind_channels(&src, &in, pixels, channels);
      dt_halide_bind_channels(&dst, &out, result, channels);
      src.buffer.flags = halide_buffer_flag_host_dirty;
      assert_int_equal(backend->reorient(&src.buffer, swap, mx ? in.width - 1 : 0, my ? in.height - 1 : 0,
                                         mx ? -1 : 1, my ? -1 : 1, &dst.buffer), 0);
      assert_int_equal(halide_copy_to_host(NULL, &dst.buffer), 0);
      halide_device_free(NULL, &src.buffer);
      halide_device_free(NULL, &dst.buffer);
      for(int y = 0; y < in.height; y++)
        for(int x = 0; x < in.width; x++)
        {
          const int u = mx ? in.width - x - 1 : x;
          const int v = my ? in.height - y - 1 : y;
          const int idx = swap ? u * out.width + v : v * out.width + u;
          assert_memory_equal(result + channels * idx, pixels + channels * (y * in.width + x),
                              channels * sizeof(float));
        }
    }
}

static void _projective_edges(void **state)
{
  const dt_iop_roi_t in = { 0, 0, 2, 1, 1.f }, out = { 0, 0, 3, 1, 1.f };
  dt_halide_buffer_t src, dst;
  float pixels[] = { .5f, .5f }, result[3];
  dt_halide_bind_channels(&src, &in, pixels, 1);
  dt_halide_bind_channels(&dst, &out, result, 1);
  src.buffer.flags = halide_buffer_flag_host_dirty;

  // x = 2 / (1 + t) rounds to 2 for all three samples, but only t > 0 is inside
  const float perspective[3][3] = { { 0, 0, 2 }, { 0, 1, 0 }, { 0x1p-26f, 0, 1 } };
  assert_int_equal(backend->projective(&src.buffer, DT_HALIDE_MATRIX(perspective),
                                       -1.f, 0.f, 1.f, 1, 0, &dst.buffer), 0);
  assert_int_equal(halide_copy_to_host(NULL, &dst.buffer), 0);
  assert_float_equal(result[0], 0.f, 0.f);
  assert_float_equal(result[1], 0.f, 0.f);
  assert_float_equal(result[2], .5f, 0.f);

  // x = (2 + t) - 3 is inside for t >= 0, including the lower boundary
  const float keystone[3][3] = { { 0x1p-26f, 0, 2 }, { 0, 1, 0 }, { 0, 0, 1 } };
  assert_int_equal(backend->clipping(&src.buffer, DT_HALIDE_MATRIX(keystone),
                                     -1.f, 0.f, 0.f, 0.f, -3.f, 0.f, 1, 0, &dst.buffer), 0);
  assert_int_equal(halide_copy_to_host(NULL, &dst.buffer), 0);
  assert_float_equal(result[0], 0.f, 0.f);
  assert_float_equal(result[1], .5f, 0.f);
  assert_float_equal(result[2], .5f, 0.f);
  halide_device_free(NULL, &src.buffer);
  halide_device_free(NULL, &dst.buffer);
}

static void _vignette_dither(void **state)
{
  // a flat image with only dither enabled exposes the seed at each position
  const dt_iop_roi_t frames[] = { { 0, 0, W, H, 1.f }, { 8, 5, 19, 13, 1.f } };
  float pixels[4 * W * H] DT_ALIGNED_ARRAY;
  float result[4 * W * H] DT_ALIGNED_ARRAY;
  for(size_t k = 0; k < G_N_ELEMENTS(pixels); k++) pixels[k] = .5f;
  for(int i = 0; i < 2; i++)
  {
    const dt_iop_roi_t *const r = &frames[i];
    dt_halide_buffer_t src, dst;
    dt_halide_bind(&src, r, pixels);
    dt_halide_bind(&dst, r, i ? result : reference);
    src.buffer.flags = halide_buffer_flag_host_dirty;
    assert_int_equal(backend->vignette(&src.buffer, .02f, .02f, .4f, .3f, 2.f, .5f,
                                       0.f, 1.f, 0.f, 0.f, 1.f / 256.f, 0, &dst.buffer), 0);
    assert_int_equal(halide_copy_to_host(NULL, &dst.buffer), 0);
    halide_device_free(NULL, &src.buffer);
    halide_device_free(NULL, &dst.buffer);
  }
  const dt_iop_roi_t r = frames[1];
  assert_memory_not_equal(result, pixels, 4 * r.width * sizeof(float));
  for(int y = 0; y < r.height; y++)
    for(int x = 0; x < r.width; x++)
      assert_float_equal(result[4 * (y * r.width + x)],
                         reference[4 * ((r.y + y) * W + r.x + x)], 1e-6f);
}

static void _bilinear_support(void **state)
{
  // for this scale the rounded first tap is just below the threshold at
  // column 511, and just above it at columns 1535 and 2047
  const float scale = 2048.f / 3908.f;
  const dt_interpolation_t *const filter = dt_interpolation_new(DT_INTERPOLATION_BILINEAR);
  const int positions[] = { 511, 1535, 2047 };
  const int first[] = { 974, 2928, 3905 };
  for(int i = 0; i < 3; i++)
  {
    const dt_iop_roi_t src = { first[i], 0, 3, 1, 1.f };
    const dt_iop_roi_t dst = { positions[i], 0, 1, 1, scale };
    dt_aligned_pixel_t basis[3] = { { 1 }, { 0, 1 }, { 0, 0, 1 } }, result;
    dt_halide_buffer_t image, output;
    dt_halide_bind(&image, &src, basis);
    dt_halide_bind(&output, &dst, result);
    image.buffer.flags = halide_buffer_flag_host_dirty;
    const dt_halide_call_t call = { backend, &image.buffer, &output.buffer };
    const int err = dt_interpolation_resample_source(filter, &call, scale, FALSE);
    assert_int_equal(dt_halide_readback(err, &output.buffer), 0);
    halide_device_free(NULL, &image.buffer);
    assert_float_equal(result[0] + result[1] + result[2], 1.f, 1e-5f);
    assert_int_equal(result[2] > 0.f, i == 0);
  }
}

static void _scaled_source(void **state)
{
  dt_dev_pixelpipe_t *const pipe = &pipe_data;
  darktable.compute_backend = backend;
  dt_iop_module_t *const exposure = _add("exposure", 100);
  *(float *)exposure->get_p(exposure->params, "exposure") = 0.f;
  *(float *)exposure->get_p(exposure->params, "black") = 0.f;
  dt_test_catalog_create_nodes(pipe, &dev);
  dt_dev_pixelpipe_change(pipe, &dev);
  dt_dev_pixelpipe_iop_t *const gain = pipe->nodes->data;
  gain->process_halide = _trace_producer;

  // half-scale bilinear gives column 2 half the weight at output column 1
  const dt_aligned_pixel_t stripe = { -.25f, 0.f, 2.f, .75f };
  memset(input, 0, sizeof(input));
  for(int y = 0; y < H; y++) copy_pixel(input + 4 * (y * W + 2), stripe);
  const char *const pref = "plugins/lighttable/export/pixel_interpolator";
  g_autofree char *original = dt_conf_get_string(pref);
  dt_conf_set_string(pref, "bilinear");
  for(int gamma = 0; gamma < 2; gamma++)
  {
    pipe->image.colorspace = gamma ? DT_IMAGE_COLORSPACE_SRGB : DT_IMAGE_COLORSPACE_NONE;
    assert_false(dt_dev_pixelpipe_process(pipe, &dev, 1, 1, 1, 1, .5f));
    dt_atomic_set_int(&pipe->shutdown, DT_DEV_PIXELPIPE_STOP_NO);
    assert_ptr_equal(pipe->halide, backend);
    const float factor = gamma ? powf(.5f, 1.f / 2.4f) : .5f;
    for_four_channels(c)
      assert_float_equal(((float *)pipe->backbuf)[c], stripe[c] * factor, 1e-5f);
  }
  dt_conf_set_string(pref, original);
}

static void _chain(void **state)
{
  dt_dev_pixelpipe_t *const pipe = &pipe_data;
  dt_iop_module_t *const exposure = _add("exposure", 100);
  dt_iop_module_t *const sigmoid = _add("sigmoid", 200);
  dt_test_catalog_create_nodes(pipe, &dev);
  dt_dev_pixelpipe_iop_t *const gain = pipe->nodes->data;
  dt_dev_pixelpipe_iop_t *const tone = pipe->nodes->next->data;
  gain->process_halide = _trace_producer;
  tone->process_halide = _trace_tone;
  *(float *)exposure->get_p(exposure->params, "exposure") = 2.f;
  *(float *)exposure->get_p(exposure->params, "black") = .125f;
  _compare(pipe, exposure, sigmoid);

  // the host tiler can pass a smaller region than the full piece, even on a GPU pipe
  const dt_iop_roi_t in = { 17, 11, 2, 1, 1.f }, out = { 18, 11, 1, 1, 1.f };
  float value[4] DT_ALIGNED_ARRAY;
  gain->process_halide = _host_tile;
  exposure->process(exposure, gain, input, value, &in, &out);
  assert_false(gain->process_failed);
  for_four_channels(c) assert_float_equal(value[c], (input[4+c] - .125f) * 8.f, 0.f);
  gain->process_halide = _trace_producer;

  *(int *)sigmoid->get_p(sigmoid->params, "base_primaries") = 2; // Display P3
  *(float *)sigmoid->get_p(sigmoid->params, "red_inset") = .12f;
  *(float *)sigmoid->get_p(sigmoid->params, "blue_rotation") = -.08f;
  *(float *)sigmoid->get_p(sigmoid->params, "purity") = .4f;
  *(float *)sigmoid->get_p(sigmoid->params, "hue_preservation") = 62.f;
  *(float *)sigmoid->get_p(sigmoid->params, "contrast_skewness") = .2f;
  *(float *)sigmoid->get_p(sigmoid->params, "display_white_target") = 200.f;
  _compare(pipe, exposure, sigmoid);

  *(int *)sigmoid->get_p(sigmoid->params, "color_processing") = 1; // RGB ratio
  _compare(pipe, exposure, sigmoid);

  if(dt_halide_on_device(backend))
  {
    fail_device = TRUE;
    const dt_iop_roi_t entire = { 0, 0, W, H, 1.f };
    assert_memory_equal(_render(pipe, entire), reference, sizeof(reference));
    assert_false(dt_halide_on_device(pipe->halide));
    fail_device = FALSE;
    assert_ptr_equal(darktable.compute_backend, backend);
    _render(pipe, entire);
    assert_ptr_equal(pipe->halide, backend);
  }

  dt_develop_blend_params_t *const blend = exposure->blend_params;
  dt_develop_blend_init_blend_parameters(blend, DEVELOP_BLEND_CS_RGB_DISPLAY);
  blend->mask_mode = DEVELOP_MASK_ENABLED | DEVELOP_MASK_CONDITIONAL;
  blend->blendif = 1u << DEVELOP_BLENDIF_RED_in;
  blend->blendif_parameters[4 * DEVELOP_BLENDIF_RED_in] = .125f;
  blend->blendif_parameters[4 * DEVELOP_BLENDIF_RED_in + 1] = .375f;
  _compare(pipe, exposure, sigmoid);
}

static void _host_fit(void **state)
{
  dt_dev_pixelpipe_t *const pipe = &pipe_data;
  dt_iop_module_t *const transfer = _add("colortransfer", 100);
  *(int *)transfer->get_p(transfer->params, "flag") = 4; // APPLY
  dt_test_catalog_create_nodes(pipe, &dev);
  dt_dev_pixelpipe_change(pipe, &dev);
  dt_dev_pixelpipe_iop_t *const piece = pipe->nodes->data;
  const dt_iop_roi_t roi = { 0, 0, W, H, 1.f };
  dt_halide_buffer_t src;
  dt_halide_bind(&src, &roi, input);
  src.buffer.flags = halide_buffer_flag_host_dirty;
  dt_halide_buffer_t *const image = dt_halide_alloc(backend, &roi);
  dt_halide_buffer_t *const output = dt_halide_alloc(backend, &roi);
  assert_int_equal(backend->copy_window(&src.buffer, 0, 0, &image->buffer), 0);
  const dt_halide_call_t call = { backend, &image->buffer, &output->buffer };
  if(dt_halide_on_device(backend)) assert_null(call.input->host);
  assert_int_equal(piece->process_halide(piece, &call), 0);
  assert_non_null(call.input->host);
  assert_memory_equal(call.input->host, input, sizeof(input));
  assert_ptr_equal(call.input->host, dt_halide_host(image));
  if(dt_halide_on_device(backend)) assert_null(call.output->host);
  dt_halide_free(output);
  dt_halide_free(image);
  halide_device_free(NULL, &src.buffer);
}

static void _shared_decode(void **state)
{
  dt_dev_pixelpipe_t second = { 0 };
  assert_true(dt_dev_pixelpipe_init_export(&second, W, H, IMAGEIO_FLOAT, FALSE));
  dt_dev_pixelpipe_t *pipes[] = { &pipe_data, &second };
  darktable.compute_backend = backend;
  _add("exposure", 100);

  for(int i = 0; i < 2; i++)
  {
    dt_dev_pixelpipe_t *const pipe = pipes[i];
    dt_dev_pixelpipe_cache_cleanup(pipe);
    assert_true(dt_dev_pixelpipe_cache_init(pipe, DT_PIPECACHE_MIN + 1));
    dt_dev_pixelpipe_set_input(pipe, &dev, input, W, H, 1.f);
    pipe->decode_id = 1;
    dt_test_catalog_create_nodes(pipe, &dev);
    dt_dev_pixelpipe_change(pipe, &dev);
    assert_false(dt_dev_pixelpipe_process(pipe, &dev, 0, 0, W, H, 1.f));
    dt_atomic_set_int(&pipe->shutdown, DT_DEV_PIXELPIPE_STOP_NO);
    assert_ptr_equal(pipe->halide, backend);
  }
  assert_memory_equal(pipe_data.backbuf, second.backbuf, sizeof(input));
  if(dt_halide_on_device(backend))
  {
    assert_ptr_not_equal(pipe_data.cache.source, second.cache.source);
    assert_null(second.cache.source->buffer.host);
    assert_true(second.cache.source->buffer.device);
    assert_int_equal(pipe_data.cache.source->buffer.device, second.cache.source->buffer.device);
  }

  // a different decode of the same file must leave the first reader intact
  float replacement[4 * W * H] DT_ALIGNED_ARRAY = { 0 };
  dt_dev_pixelpipe_set_input(&second, &dev, replacement, W, H, 1.f);
  second.decode_id = 2;
  assert_false(dt_dev_pixelpipe_process(&second, &dev, 0, 0, W, H, 1.f));
  dt_atomic_set_int(&second.shutdown, DT_DEV_PIXELPIPE_STOP_NO);
  assert_memory_not_equal(pipe_data.backbuf, second.backbuf, sizeof(input));
  if(dt_halide_on_device(backend))
    assert_int_not_equal(pipe_data.cache.source->buffer.device, second.cache.source->buffer.device);
  dt_dev_pixelpipe_cleanup(&second);
  dt_halide_release_unused();
  const float west = ((float *)pipe_data.backbuf)[4 * (W + 1)];
  assert_false(dt_dev_pixelpipe_process(&pipe_data, &dev, 1, 1, W - 2, H - 2, 1.f));
  dt_atomic_set_int(&pipe_data.shutdown, DT_DEV_PIXELPIPE_STOP_NO);
  assert_float_equal(((float *)pipe_data.backbuf)[0], west, 1e-6f);
  assert_ptr_equal(pipe_data.halide, backend);
}

static void _retained_input(void **state)
{
  dt_dev_pixelpipe_t *const pipe = &pipe_data;
  dt_dev_pixelpipe_cache_cleanup(pipe);
  assert_true(dt_dev_pixelpipe_cache_init(pipe, DT_PIPECACHE_MIN + 1));
  darktable.compute_backend = backend;
  _add("exposure", 100);
  dt_iop_module_t *const sigmoid = _add("sigmoid", 200);
  dt_test_catalog_create_nodes(pipe, &dev);
  dt_dev_pixelpipe_change(pipe, &dev);
  dt_dev_pixelpipe_iop_t *const gain = pipe->nodes->data;
  dt_dev_pixelpipe_iop_t *const tone = pipe->nodes->next->data;
  gain->process_halide = _trace_producer;
  tone->process_halide = _trace_tone;
  pipe->edit = tone;
  const dt_iop_roi_t roi = { 0, 0, W, H, 1.f };
  producer_calls = 0;
  _render(pipe, roi);
  assert_int_equal(producer_calls, 1);
  const uint64_t original = producer_device;
  dt_halide_release_unused();

  // the edit changes only the consumer. Its input must still be the producer's allocation
  *(float *)sigmoid->get_p(sigmoid->params, "contrast_skewness") = .25f;
  dt_iop_commit_params(sigmoid, sigmoid->params, sigmoid->blend_params, pipe, tone);
  memcpy(reference, _render(pipe, roi), sizeof(reference));
  assert_int_equal(producer_calls, 1);
  assert_int_equal(producer_device, original);

  // invalidate the source and compare with the same edit evaluated from scratch
  dt_dev_pixelpipe_cache_flush(pipe);
  assert_null(pipe->cache.source);
  assert_memory_equal(reference, _render(pipe, roi), sizeof(reference));
  assert_int_equal(producer_calls, 2);
  if(dt_halide_on_device(backend))
  {
    assert_non_null(pipe->cache.source);
    assert_null(pipe->cache.source->buffer.host);
    dt_dev_pixelpipe_cache_request(pipe, tone->iop_order);
    fail_device = TRUE;
    const float *const retry = _render(pipe, roi);
    fail_device = FALSE;
    assert_int_equal(producer_calls, 3);
    assert_false(dt_halide_on_device(pipe->halide));
    assert_null(pipe->cache.source);
    for(size_t i = 0; i < G_N_ELEMENTS(reference); i++)
      assert_float_equal(retry[i], reference[i], 2e-5f);
  }
}

static void _sharpen_window(void **state)
{
  dt_dev_pixelpipe_t *const pipe = &pipe_data;
  dt_iop_module_t *const sharpen = _add("sharpen", 100);
  *(float *)sharpen->get_p(sharpen->params, "radius") = 2.f;
  *(float *)sharpen->get_p(sharpen->params, "threshold") = 0.f;
  dev.image_storage.buf_dsc.cst = IOP_CS_LAB;
  dt_dev_pixelpipe_set_input(pipe, &dev, input, W, H, 1.f);
  dt_test_catalog_create_nodes(pipe, &dev);
  dt_dev_pixelpipe_change(pipe, &dev);
  darktable.compute_backend = backend;

  // the same impulse touches the top of a viewport and the interior of the image
  const int x = 18, y = 9;
  memset(input, 0, sizeof(input));
  input[4 * (y * W + x)] = input[4 * x] = 50.f;
  const dt_iop_roi_t windows[] = { { 0, 0, W, H, 1.f }, { 6, y, 24, 11, 1.f }, { x, y, 1, 1, 1.f } };
  for(size_t i = 0; i < G_N_ELEMENTS(windows); i++)
  {
    const dt_iop_roi_t r = windows[i];
    assert_false(dt_dev_pixelpipe_process(pipe, &dev, r.x, r.y, r.width, r.height, r.scale));
    dt_atomic_set_int(&pipe->shutdown, DT_DEV_PIXELPIPE_STOP_NO);
    assert_ptr_equal(pipe->halide, backend);
    const float *const out = pipe->backbuf;
    if(!i)
    {
      memcpy(reference, out, sizeof(reference));
      assert_true(reference[4 * (y * W + x)] > 70.f);
      assert_float_equal(reference[4 * x], 50.f, 1e-5f);
    }
    else
      for(int j = 0; j < r.height; j++)
        for(int k = 0; k < r.width; k++)
          assert_float_equal(out[4 * (j * r.width + k)],
                             reference[4 * ((j + r.y) * W + r.x + k)], 1e-4f);
  }
}

static void _local_contrast_window(void **state)
{
  _add("bilat", 100);
  dt_test_catalog_create_nodes(&pipe_data, &dev);
  dt_dev_pixelpipe_change(&pipe_data, &dev);
  const dt_dev_pixelpipe_iop_t *const piece = pipe_data.nodes->data;
  const dt_iop_roi_t grid = { 13, -7, W, H, 1.f };
  for(int i = 0; i < W * H; i++) input[4 * i] = (i * 37) % 101;
  dt_halide_buffer_t src;
  dt_halide_bind(&src, &grid, input);
  src.buffer.flags = halide_buffer_flag_host_dirty;

  const dt_iop_roi_t windows[] = {
    grid, { grid.x + 5, grid.y + 3, 19, 14, 1.f }, { grid.x, grid.y, 1, 1, 1.f },
    { grid.x + W - 1, grid.y + H - 1, 1, 1, 1.f }
  };
  for(size_t i = 0; i < G_N_ELEMENTS(windows); i++)
  {
    const dt_iop_roi_t r = windows[i];
    dt_halide_buffer_t *const dst = dt_halide_alloc(backend, &r);
    const dt_halide_call_t call = { backend, &src.buffer, &dst->buffer };
    assert_int_equal(piece->process_halide(piece, &call), 0);
    const float *const pixels = dt_halide_host(dst);
    if(!i) memcpy(reference, pixels, sizeof(reference));
    else
      for(int y = 0; y < r.height; y++)
        for(int x = 0; x < r.width; x++)
          assert_float_equal(pixels[4 * (y * r.width + x)],
                             reference[4 * ((r.y - grid.y + y) * W + r.x - grid.x + x)], 1e-4f);
    dt_halide_free(dst);
  }
  halide_device_free(NULL, &src.buffer);
}

static void _heal_stop(void **state)
{
  // the next checkerboard sweep has a nonzero correction. A converged
  // predecessor freezes the current pixels, including the alpha channel
  const dt_iop_roi_t window = { 7, 5, 5, 5, 1.f };
  float pixels[5 * 5 * 4] DT_ALIGNED_ARRAY = { 0 };
  float mask[5 * 5] DT_ALIGNED_ARRAY = { 0 };
  mask[12] = 1.f;
  for_four_channels(c) pixels[4 * 12 + c] = c + 1.f;
  dt_halide_buffer_t image, coverage;
  dt_halide_bind(&image, &window, pixels);
  dt_halide_bind_channels(&coverage, &window, mask, 1);
  image.buffer.flags = coverage.buffer.flags = halide_buffer_flag_host_dirty;
  dt_halide_buffer_t *const out = dt_halide_alloc(backend, &window);
  float error, previous;
  halide_buffer_t residual = { .host = (uint8_t *)&error, .type = { .code = halide_type_float, .bits = 32 } };
  halide_buffer_t prior = { .host = (uint8_t *)&previous, .type = residual.type };
  for(int run = 0; run < 2; run++)
  {
    previous = run ? 1.f : 0.f;
    prior.flags = halide_buffer_flag_host_dirty;
    assert_int_equal(backend->retouch_heal_next(&image.buffer, &coverage.buffer, .25f,
                                                  &prior, 1.f, &out->buffer, &residual), 0);
    assert_int_equal(halide_copy_to_host(NULL, &residual), 0);
    assert_float_equal(error, run ? 14.f : 0.f, 1e-6f);
    const float *const result = dt_halide_host(out);
    for_four_channels(c) assert_float_equal(result[4 * 12 + c], run ? 0.f : c + 1.f, 1e-6f);
  }
  halide_device_free(NULL, &residual);
  halide_device_free(NULL, &prior);
  halide_device_free(NULL, &image.buffer);
  halide_device_free(NULL, &coverage.buffer);
  dt_halide_free(out);
}

static void _particle_tail(void **state)
{
  const dt_iop_roi_t roi = { 0, 0, 1, 1, 1.f };
  float position[3] = { 0.f }, density[3];
  const float curves[SF_NLE * SF_GRAIN_MAX_SUBLAYERS * 3] = { 0.f };
  dt_halide_buffer_t *const table = dt_halide_table(curves, G_N_ELEMENTS(curves));
  dt_halide_buffer_t src, dst;
  dt_halide_bind_channels(&src, &roi, position, 3);
  dt_halide_bind_channels(&dst, &roi, density, 3);
  src.buffer.flags = halide_buffer_flag_host_dirty;
  // the 0.999999936 quantile of Poisson(3) is 16. A rounded CDF can
  // miss by one grain but must stop advancing before the loop limit
  assert_int_equal(backend->spektra_particle(&src.buffer, &table->buffer, 0, 1, 0xad47e343u,
                                            3.f, 3.f, 3.f, 6.f, 6.f, 6.f, 6.f, 6.f, 6.f,
                                            0.f, 0.f, 0.f, &dst.buffer), 0);
  assert_int_equal(halide_copy_to_host(NULL, &dst.buffer), 0);
  for_three_channels(c) assert_float_equal(density[c], 16.f, 1.f);
  halide_device_free(NULL, &src.buffer);
  halide_device_free(NULL, &dst.buffer);
  dt_halide_free(table);
}

static void _grain_window(void **state)
{
  dt_dev_pixelpipe_t *const pipe = &pipe_data;
  _add("grain", 100);
  g_strlcpy(dev.image_storage.filename, "grain.raw", sizeof(dev.image_storage.filename));
  dev.image_storage.buf_dsc.cst = IOP_CS_LAB;
  for(int i = 0; i < W * H; i++)
  {
    input[4*i] = 50.f;
    input[4*i+1] = input[4*i+2] = 0.f;
    input[4*i+3] = .5f;
  }
  dt_dev_pixelpipe_set_input(pipe, &dev, input, W, H, 1.f);
  dt_test_catalog_create_nodes(pipe, &dev);
  dt_dev_pixelpipe_change(pipe, &dev);
  darktable.compute_backend = backend;

  // the filename sets one phase for every window, including downsampled views
  for(int divisor = 1; divisor <= 2; divisor++)
  {
    const int width = W / divisor, height = H / divisor;
    const float scale = 1.f / divisor;
    assert_false(dt_dev_pixelpipe_process(pipe, &dev, 0, 0, width, height, scale));
    dt_atomic_set_int(&pipe->shutdown, DT_DEV_PIXELPIPE_STOP_NO);
    assert_ptr_equal(pipe->halide, backend);
    memcpy(reference, pipe->backbuf, 4 * width * height * sizeof(float));
    assert_memory_not_equal(reference, input, 4 * width * sizeof(float));
    const dt_iop_roi_t r = { 4, 3, 15, 7, scale };
    assert_false(dt_dev_pixelpipe_process(pipe, &dev, r.x, r.y, r.width, r.height, r.scale));
    dt_atomic_set_int(&pipe->shutdown, DT_DEV_PIXELPIPE_STOP_NO);
    assert_ptr_equal(pipe->halide, backend);
    const float *const out = pipe->backbuf;
    for(int y = 0; y < r.height; y++)
      for(int x = 0; x < r.width; x++)
      {
        const int dst = 4 * (y * r.width + x);
        assert_float_equal(out[dst], reference[4 * ((r.y + y) * width + r.x + x)], 1e-3f);
        assert_float_equal(out[dst + 3], .5f, 1e-5f);
      }
  }
}

static int _trace_conversion(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  if(dt_halide_on_device(call->backend))
  {
    assert_null(call->input->host);
    assert_true(call->input->device);
    assert_true(call->input->flags & halide_buffer_flag_device_dirty);
    device_calls++;
  }
  return piece->module->process_halide(piece, call);
}

static void _profile_window(void **state)
{
  dt_dev_pixelpipe_t *const pipe = &pipe_data;
  dt_iop_module_t *const contrast = _add("colorcontrast", 100);
  *(float *)contrast->get_p(contrast->params, "a_steepness") = .8f;
  *(float *)contrast->get_p(contrast->params, "b_steepness") = .7f;
  _add("exposure", 200);
  dt_test_catalog_create_nodes(pipe, &dev);
  dt_dev_pixelpipe_change(pipe, &dev);
  for(GList *it = pipe->nodes; it; it = it->next)
    ((dt_dev_pixelpipe_iop_t *)it->data)->process_halide = _trace_conversion;
  darktable.compute_backend = backend;

  const dt_colorspaces_color_profile_type_t types[] = {
    DT_COLORSPACE_LIN_REC2020, DT_COLORSPACE_SRGB, DT_COLORSPACE_PQ_REC2020, DT_COLORSPACE_HLG_REC2020
  };
  const dt_iop_roi_t r = { 5, 3, 17, 9, 1.f };
  for(int i = 0; i < 4 * W * H; i++) input[i] = .15f + (i % 13) * .025f;
  for(size_t t = 0; t < G_N_ELEMENTS(types); t++)
  {
    const dt_iop_order_iccprofile_info_t *const profile =
      dt_ioppr_set_pipe_work_profile_info(&dev, pipe, types[t], "", INTENT_RELATIVE_COLORIMETRIC);
    assert_int_equal(profile->type, types[t]);
    // the public host API also accepts aliased storage across multiple strips
    dt_iop_colorspace_type_t space = IOP_CS_RGB;
    memcpy(reference, input, sizeof(input));
    dt_ioppr_transform_image_colorspace(contrast, reference, reference, 1, W * H,
                                        space, IOP_CS_LAB, &space, profile);
    assert_int_equal(space, IOP_CS_LAB);
    dt_ioppr_transform_image_colorspace(contrast, reference, reference, 1, W * H,
                                        space, IOP_CS_RGB, &space, profile);
    assert_int_equal(space, IOP_CS_RGB);
    for(size_t i = 0; i < G_N_ELEMENTS(input); i++)
      assert_float_equal(reference[i], input[i], 1e-3f);

    device_calls = 0;
    assert_false(dt_dev_pixelpipe_process(pipe, &dev, r.x, r.y, r.width, r.height, r.scale));
    dt_atomic_set_int(&pipe->shutdown, DT_DEV_PIXELPIPE_STOP_NO);
    assert_ptr_equal(pipe->halide, backend);
    assert_int_equal(device_calls, dt_halide_on_device(backend) ? 2 : 0);

    // the Lab operation sits between two profile conversions on the same image grid
    const float *const result = pipe->backbuf;
    for(int y = 0; y < r.height; y++)
      for(int x = 0; x < r.width; x++)
      {
        const float *const pixel = input + 4 * ((r.y + y) * W + r.x + x);
        dt_aligned_pixel_t xyz, lab, linear, expected;
        dt_ioppr_rgb_to_xyz(pixel, xyz, profile);
        dt_XYZ_to_Lab(xyz, lab);
        lab[1] *= .8f;
        lab[2] *= .7f;
        dt_Lab_to_XYZ(lab, xyz);
        dt_apply_transposed_color_matrix(xyz, profile->matrix_out_transposed, linear);
        linear[3] = pixel[3];
        dt_ioppr_encode_rgb(linear, expected, profile);
        for_four_channels(c)
          assert_float_equal(result[4 * (y * r.width + x) + c], expected[c], c == 3 ? 0.f : 1e-3f);
      }
  }
}

// a conversion that can't be done passes the pixels through, whatever the output held
static void _failed_conversion(void **state)
{
  dt_iop_module_t *const module = _add("exposure", 200);
  const dt_iop_order_iccprofile_info_t *const matrix =
    dt_ioppr_add_profile_info_to_list(&dev, DT_COLORSPACE_LIN_REC2020, "", INTENT_RELATIVE_COLORIMETRIC);
  assert_true(dt_halide_matrix_profile(matrix));
  // LittleCMS rejects an unknown intent
  dt_iop_order_iccprofile_info_t icc = *matrix;
  icc.matrix_in[0][0] = NAN;
  icc.intent = 99;
  assert_false(dt_halide_matrix_profile(&icc));

  const struct
  {
    const dt_iop_order_iccprofile_info_t *profile;
    dt_iop_colorspace_type_t from, to;
  } cases[] = { { matrix, IOP_CS_RGB, IOP_CS_LCH }, { &icc, IOP_CS_RGB, IOP_CS_LCH },
                { &icc, IOP_CS_RGB, IOP_CS_LAB }, { &icc, IOP_CS_LAB, IOP_CS_RGB } };
  const dt_aligned_pixel_t pixels[] = { { .2f, .3f, .4f, .5f }, { 1.1f, .7f, .45f, .75f } };
  dt_aligned_pixel_t output[G_N_ELEMENTS(pixels)];
  for(size_t i = 0; i < G_N_ELEMENTS(cases); i++)
  {
    memset(output, 0xff, sizeof(output));
    dt_iop_colorspace_type_t space = cases[i].to;
    dt_ioppr_transform_image_colorspace(module, pixels[0], output[0], G_N_ELEMENTS(pixels), 1,
                                        cases[i].from, cases[i].to, &space, cases[i].profile);
    assert_int_equal(space, cases[i].from);
    assert_memory_equal(output, pixels, sizeof(pixels));
  }

  const dt_iop_order_iccprofile_info_t *const srgb =
    dt_ioppr_add_profile_info_to_list(&dev, DT_COLORSPACE_SRGB, "", INTENT_RELATIVE_COLORIMETRIC);
  memset(output, 0xff, sizeof(output));
  dt_ioppr_transform_image_colorspace_rgb(pixels[0], output[0], G_N_ELEMENTS(pixels), 1, srgb, &icc, "test");
  assert_memory_equal(output, pixels, sizeof(pixels));
}

static void _rgb_profiles(void **state)
{
  const dt_colorspaces_color_profile_type_t pairs[][2] = {
    { DT_COLORSPACE_LIN_REC709, DT_COLORSPACE_LIN_REC2020 },
    { DT_COLORSPACE_LIN_REC2020, DT_COLORSPACE_SRGB },
    { DT_COLORSPACE_SRGB, DT_COLORSPACE_LIN_REC709 },
    { DT_COLORSPACE_SRGB, DT_COLORSPACE_ADOBERGB },
    { DT_COLORSPACE_PQ_REC2020, DT_COLORSPACE_HLG_REC2020 },
    { DT_COLORSPACE_HLG_REC2020, DT_COLORSPACE_SRGB },
    { DT_COLORSPACE_SRGB, DT_COLORSPACE_PQ_REC2020 }
  };
  dt_aligned_pixel_t pixels[] = { { .2f, .3f, .4f, .5f }, { 1.1f, .7f, .45f, .75f },
                                  { -.1f, .6f, .28f, .25f } };
  const dt_iop_roi_t roi = { 5, 17, G_N_ELEMENTS(pixels), 1, 1.f };
  for(size_t i = 0; i < G_N_ELEMENTS(pairs); i++)
  {
    const dt_iop_order_iccprofile_info_t *const from =
      dt_ioppr_add_profile_info_to_list(&dev, pairs[i][0], "", INTENT_RELATIVE_COLORIMETRIC);
    const dt_iop_order_iccprofile_info_t *const to =
      dt_ioppr_add_profile_info_to_list(&dev, pairs[i][1], "", INTENT_RELATIVE_COLORIMETRIC);
    assert_true(dt_halide_matrix_profile(from));
    assert_true(dt_halide_matrix_profile(to));
    dt_aligned_pixel_t actual[G_N_ELEMENTS(pixels)], inplace[G_N_ELEMENTS(pixels)];
    memcpy(inplace, pixels, sizeof(pixels));
    dt_ioppr_transform_image_colorspace_rgb(inplace[0], inplace[0], roi.width, roi.height,
                                            from, to, "test in-place transform");
    dt_halide_buffer_t src, dst;
    dt_halide_bind(&src, &roi, pixels);
    dt_halide_bind(&dst, &roi, actual);
    src.buffer.flags = halide_buffer_flag_host_dirty;
    const dt_halide_call_t call = { backend, &src.buffer, &dst.buffer };
    assert_int_equal(dt_halide_rgb(&call, from, to), 0);
    assert_int_equal(halide_copy_to_host(NULL, &dst.buffer), 0);
    halide_device_free(NULL, &src.buffer);
    halide_device_free(NULL, &dst.buffer);

    // compare the composed matrix with the individual transforms through XYZ
    for(int k = 0; k < roi.width; k++)
    {
      dt_aligned_pixel_t xyz, linear, expected;
      dt_ioppr_rgb_to_xyz(pixels[k], xyz, from);
      dt_apply_transposed_color_matrix(xyz, to->matrix_out_transposed, linear);
      linear[3] = pixels[k][3];
      dt_ioppr_encode_rgb(linear, expected, to);
      for_four_channels(c)
      {
        assert_float_equal(actual[k][c], expected[c], c == 3 ? 0.f : 1e-3f);
        assert_float_equal(inplace[k][c], expected[c], c == 3 ? 0.f : 1e-3f);
      }
    }
  }
}

static void _color_path(void **state)
{
  dt_dev_pixelpipe_t *const pipe = &pipe_data;
  _add("exposure", 100);
  dt_iop_module_t *const colorin = _add("colorin", 200);
  _add("channelmixerrgb", 300);
  _add("sigmoid", 400);
  *(int *)colorin->get_p(colorin->params, "type") = DT_COLORSPACE_LIN_REC709;
  *(int *)colorin->get_p(colorin->params, "type_work") = DT_COLORSPACE_LIN_REC2020;
  *(gboolean *)colorin->get_p(colorin->params, "output_rgb") = FALSE;
  dt_test_catalog_create_nodes(pipe, &dev);
  dt_dev_pixelpipe_change(pipe, &dev);
  dt_dev_pixelpipe_iop_t *const profile = pipe->nodes->next->data;
  dt_dev_pixelpipe_iop_t *const calibration = pipe->nodes->next->next->data;
  dt_dev_pixelpipe_iop_t *const tone = g_list_last(pipe->nodes)->data;
  calibration->process_halide = _trace_producer;
  tone->process_halide = _trace_tone;

  const dt_iop_roi_t window = { 5, 3, 33, 17, 1.f };
  const size_t samples = (size_t)4 * window.width * window.height;
  darktable.compute_backend = dt_halide_backend(NULL);
  memcpy(reference, _render(pipe, window), samples * sizeof(float));
  assert_int_equal(profile->plan.format.cst, IOP_CS_LAB);
  assert_int_equal(calibration->plan.input_cst, IOP_CS_RGB);
  darktable.compute_backend = backend;
  const float *const out = _render(pipe, window);
  for(size_t k = 0; k < samples; k++)
    assert_float_equal(out[k], reference[k], 1e-3f);
}

int main(int argc, char *argv[])
{
  const int init = dt_test_catalog_init(argc > 1 ? argv[1] : NULL);
  if(init) return init;
  backend = darktable.compute_backend;
  const struct CMUnitTest tests[] = {
    cmocka_unit_test(_mask_ramp),
    cmocka_unit_test(_fixed_curve),
    cmocka_unit_test(_zero_endpoint),
    cmocka_unit_test(_lowpass_black),
    cmocka_unit_test(_lut3d),
    cmocka_unit_test(_raw_correction),
    cmocka_unit_test(_raw_sites),
    cmocka_unit_test(_gain_map_views),
    cmocka_unit_test(_scene_hue),
    cmocka_unit_test(_raw_markers),
    cmocka_unit_test(_picker),
    cmocka_unit_test(_histogram),
    cmocka_unit_test(_color_measurements),
    cmocka_unit_test_setup_teardown(_detail_plane, _setup, _teardown),
    cmocka_unit_test(_curve_bindings),
    cmocka_unit_test(_coefficients),
    cmocka_unit_test(_sample_storage),
    cmocka_unit_test(_gaussian_window),
    cmocka_unit_test(_orient_windows),
    cmocka_unit_test(_projective_edges),
    cmocka_unit_test(_vignette_dither),
    cmocka_unit_test(_bilinear_support),
    cmocka_unit_test_setup_teardown(_scaled_source, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_chain, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_host_fit, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_shared_decode, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_retained_input, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_sharpen_window, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_local_contrast_window, _setup, _teardown),
    cmocka_unit_test(_heal_stop),
    cmocka_unit_test(_particle_tail),
    cmocka_unit_test_setup_teardown(_grain_window, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_profile_window, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_failed_conversion, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_rgb_profiles, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_color_path, _setup, _teardown)
  };
  const int rc = cmocka_run_group_tests(tests, NULL, NULL);
  dt_test_catalog_teardown(NULL);
  return rc;
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
