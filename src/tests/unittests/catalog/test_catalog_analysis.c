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
#include "develop/blend.h"
#include "develop/frame.h"
#include "develop/imageop_math.h"
#include "develop/preview_data.h"
#include "common/iop_profile.h"
#include "develop/pixelpipe.h"
#include "develop/tiling.h"
#include "halide/kernels.h"

#ifdef _WIN32
#include "win/main_wrapper.h"
#endif

static dt_develop_t dev;
static dt_develop_t *saved;
static dt_dev_pixelpipe_t pipe_data;
static dt_iop_module_t *module;
static int runs;

enum { W = 128, H = 96 };
static float pixels[W * H * 4] DT_ALIGNED_ARRAY;
static float reference[W * H * 4] DT_ALIGNED_ARRAY;

static int _cancel_highlights(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  const int err = piece->module->process_halide(piece, call);
  dt_dev_pixelpipe_set_shutdown(piece->pipe, DT_DEV_PIXELPIPE_STOP_NODES);
  return err;
}

static int _setup(void **state)
{
  saved = darktable.develop;
  dt_dev_init(&dev, TRUE);
  dev.gui_attached = FALSE;
  darktable.develop = &dev;
  dev.image_storage.id = dt_test_catalog_image("mire1.cr2");
  memset(&pipe_data, 0, sizeof(pipe_data));
  assert_true(dt_dev_pixelpipe_init_export(&pipe_data, W, H, IMAGEIO_FLOAT, FALSE));
  *state = &pipe_data;
  return 0;
}

static int _teardown(void **state)
{
  dt_dev_pixelpipe_cleanup(&pipe_data);
  dt_dev_cleanup(&dev);
  darktable.develop = saved;
  return 0;
}

static dt_iop_module_t *_add(const char *op, const int order)
{
  dt_iop_module_t *const m = calloc(1, sizeof(*m));
  assert_false(dt_iop_load_module_by_so(m, dt_iop_get_module_so(op), &dev));
  memcpy(m->params, m->default_params, m->params_size);
  m->enabled = TRUE;
  m->iop_order = order;
  dev.iop = g_list_append(dev.iop, m);
  return m;
}

static int _trace_halide(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  const int err = piece->module->process_halide(piece, call);
  if(!err && call->backend == darktable.compute_backend) runs++;
  return err;
}

static void _load(dt_dev_pixelpipe_t *pipe, const char *op)
{
  module = _add(op, 100);
  dev.image_storage.buf_dsc = (dt_iop_buffer_dsc_t){
    .channels = 4, .datatype = TYPE_FLOAT, .cst = module->default_colorspace(module, pipe, NULL)
  };
  dt_dev_pixelpipe_set_input(pipe, &dev, pixels, W, H, 1.f);
  dt_test_catalog_create_nodes(pipe, &dev);
  dt_dev_pixelpipe_iop_t *const piece = g_list_last(pipe->nodes)->data;
  piece->process_halide = _trace_halide;
  dt_ioppr_set_pipe_work_profile_info(&dev, pipe, DT_COLORSPACE_LIN_REC2020, "", INTENT_RELATIVE_COLORIMETRIC);
  pipe->input_profile_info = pipe->work_profile_info;
}

static const float *_render_scaled(dt_dev_pixelpipe_t *pipe, const int x, const int y,
                                   const int w, const int h, const float scale)
{
  const int before = runs;
  assert_false(dt_dev_pixelpipe_process(pipe, &dev, x, y, w, h, scale));
  dt_atomic_set_int(&pipe->shutdown, DT_DEV_PIXELPIPE_STOP_NO);
  assert_int_equal(runs, before + 1);
  assert_ptr_equal(pipe->halide, darktable.compute_backend);
  return pipe->backbuf;
}

static const float *_render(dt_dev_pixelpipe_t *pipe, const int x, const int y, const int w, const int h)
{
  return _render_scaled(pipe, x, y, w, h, 1.f);
}

static void _border_windows(dt_dev_pixelpipe_t *pipe)
{
  dt_dev_pixelpipe_iop_t *const piece = pipe->nodes->data;
  dt_iop_commit_params(module, module->params, module->blend_params, pipe, piece);
  dt_dev_pixelpipe_get_dimensions(pipe, &dev, W, H, &pipe->processed_width, &pipe->processed_height);
  const int w = pipe->processed_width, h = pipe->processed_height;
  assert_int_equal(w, W + 15);
  assert_int_equal(h, H + 15);
  for(int i = 0; i < W * H * 4; i++) pixels[i] = (i % 509) / 512.f;
  g_autofree float *whole = g_malloc_n(w * h, 4 * sizeof(float));
  memcpy(whole, _render(pipe, 0, 0, w, h), w * h * 4 * sizeof(float));

  float origin[2] DT_ALIGNED_ARRAY = { 0.f, 0.f };
  module->distort_transform(module, piece, origin, 1);
  assert_float_equal(origin[0], 8.f, 0.f);
  assert_float_equal(origin[1], 8.f, 0.f);
  assert_memory_equal(whole + 4 * (8 * w + 8), pixels, 4 * sizeof(float));

  // a solid input mask must end exactly where the opaque frame begins
  float mask[W * H] DT_ALIGNED_ARRAY;
  for(int i = 0; i < W * H; i++) mask[i] = 1.f;
  // interior, frame line, border alone and the last image pixel
  const dt_iop_roi_t windows[] = {
    { 19, 11, 13, 7, 1.f }, { 0, 0, 5, 5, 1.f }, { 3, 2, 11, 13, 1.f },
    { w-4, h-4, 4, 4, 1.f }, { W+7, H+7, 1, 1, 1.f }
  };
  for(size_t k = 0; k < G_N_ELEMENTS(windows); k++)
  {
    const dt_iop_roi_t r = windows[k];
    const float *const out = _render(pipe, r.x, r.y, r.width, r.height);
    for(int y = 0; y < r.height; y++)
      assert_memory_equal(out + 4 * y * r.width, whole + 4 * ((y + r.y) * w + r.x),
                          4 * r.width * sizeof(float));
    module->distort_mask(module, piece, mask, reference, &piece->processed_roi_in, &r);
    assert_false(piece->process_failed);
    for(int i = 0; i < r.width * r.height; i++)
      assert_float_equal(reference[i], (out[4*i+3] < 1.f ? 1.f : 0.f), 0.f);
  }
}

static void _framing(void **state)
{
  _load(*state, "borders");
  *(float *)module->get_p(module->params, "size") = 15.f / (W + 15);
  *(float *)module->get_p(module->params, "frame_size") = .3f;
  _border_windows(*state);
}

static void _enlarge(void **state)
{
  _load(*state, "enlargecanvas");
  *(float *)module->get_p(module->params, "percent_left") = 810.f / W;
  *(float *)module->get_p(module->params, "percent_right") = 710.f / W;
  *(float *)module->get_p(module->params, "percent_top") = 810.f / H;
  *(float *)module->get_p(module->params, "percent_bottom") = 710.f / H;
  _border_windows(*state);
}

static void _mirror_axis(void **state)
{
  // rounding the float product down would discard the last requested column
  assert_int_equal(dt_dev_scaled_size(41, 32.f / 41.f), 32);
  dt_dev_pixelpipe_t *const pipe = *state;
  dt_iop_module_t *const stretch = _add("scalepixels", 50);
  stretch->enabled = FALSE;
  _load(pipe, "flip");
  dt_dev_pixelpipe_iop_t *const piece = pipe->nodes->next->data;
  *(dt_image_orientation_t *)module->get_p(module->params, "orientation") = ORIENTATION_FLIP_X;
  dt_iop_commit_params(module, module->params, module->blend_params, pipe, piece);
  dt_dev_pixelpipe_get_dimensions(pipe, &dev, W, H, &pipe->processed_width, &pipe->processed_height);

  // the nearest mirror axis is 76, but only samples 0 through 75 exist
  for(int i = 0; i < W * H; i++)
    for_four_channels(c) pixels[4*i+c] = (float)(i % W) / W;
  const float *const samples = _render_scaled(pipe, 0, 2, 3, 1, .6f);
  assert_int_equal(piece->processed_roi_in.x, 74);
  assert_int_equal(piece->processed_roi_in.width, 2);
  assert_float_equal(samples[0], samples[4], 0.f);
  assert_true(samples[4] > samples[8]);
  const float mask[] = { .25f, .75f };
  float mirrored[3];
  module->distort_mask(module, piece, mask, mirrored, &piece->processed_roi_in, &piece->processed_roi_out);
  assert_float_equal(mirrored[0], .75f, 0.f);
  assert_float_equal(mirrored[1], .75f, 0.f);
  assert_float_equal(mirrored[2], .25f, 0.f);

  // preview points use the last full-resolution site even before a full render
  dev.image_storage.width = dev.image_storage.p_width = 101;
  dev.image_storage.height = dev.image_storage.p_height = 79;
  dt_dev_pixelpipe_set_input(pipe, &dev, pixels, 50, 39, 2.f);
  dt_dev_pixelpipe_get_dimensions(pipe, &dev, 50, 39, &pipe->processed_width, &pipe->processed_height);
  float point[] = { 0.f, 0.f };
  assert_true(module->distort_transform(module, piece, point, 1));
  assert_float_equal(point[0], 50.f, 0.f);

  // the stretch rounds to 63 pixels in the preview and 127 at full resolution
  dt_dev_pixelpipe_iop_t *const before = pipe->nodes->data;
  before->enabled = TRUE;
  *(float *)stretch->get_p(stretch->params, "pixel_aspect_ratio") = 1.25f;
  dt_iop_commit_params(stretch, stretch->params, stretch->blend_params, pipe, before);
  dt_dev_pixelpipe_get_dimensions(pipe, &dev, 50, 39, &pipe->processed_width, &pipe->processed_height);
  point[0] = 0.f;
  assert_true(module->distort_transform(module, piece, point, 1));
  assert_float_equal(point[0], 63.f, 0.f);
}

static void _framed_crop(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  dt_iop_module_t *const crop = _add("crop", 50);
  *(float *)crop->get_p(crop->params, "cx") = .25f;
  *(float *)crop->get_p(crop->params, "cy") = .125f;
  *(float *)crop->get_p(crop->params, "cw") = 1.f;
  *(float *)crop->get_p(crop->params, "ch") = 1.f;
  *(int *)crop->get_p(crop->params, "ratio_d") = 0;
  *(int *)crop->get_p(crop->params, "ratio_n") = 0;
  _load(pipe, "borders");
  *(float *)module->get_p(module->params, "size") = .2f;
  dt_iop_commit_params(crop, crop->params, crop->blend_params, pipe, pipe->nodes->data);
  dt_iop_commit_params(module, module->params, module->blend_params, pipe, pipe->nodes->next->data);
  dt_dev_pixelpipe_get_dimensions(pipe, &dev, W, H, &pipe->processed_width, &pipe->processed_height);

  // the crop already subtracted its origin before the border adds twelve pixels
  float point[2] DT_ALIGNED_ARRAY = { W/4, H/8 };
  assert_true(dt_dev_pixelpipe_transform(pipe, FALSE, 0, DT_DEV_TRANSFORM_DIR_ALL, point, 1));
  assert_float_equal(point[0], 12.f, 0.f);
  assert_float_equal(point[1], 12.f, 0.f);
  memset(pixels, 0, sizeof(pixels));
  pixels[4 * (W * (H/8) + W/4)] = .5f;
  assert_float_equal(_render(pipe, 12, 12, 1, 1)[0], .5f, 0.f);
}

static void _compare(dt_dev_pixelpipe_t *pipe, const float tolerance)
{
  dt_iop_commit_params(module, module->default_params, module->default_blendop_params, pipe, pipe->nodes->data);
  dt_dev_pixelpipe_get_dimensions(pipe, &dev, W, H, &pipe->processed_width, &pipe->processed_height);
  memcpy(reference, _render(pipe, 0, 0, W, H), sizeof(reference));
  // a non-zero origin and a narrow, odd stride catch reads in the wrong coordinates
  const int x = 37, y = 23, w = 55, h = 41;
  const float *const window = _render(pipe, x, y, w, h);
  for(int j = 0; j < h; j++)
    for(int i = 0; i < w; i++)
    {
      const size_t src = 4 * ((y + j) * W + x + i);
      const size_t dst = 4 * (j * w + i);
      for_three_channels(c)
        assert_float_equal(window[dst+c], reference[src+c], tolerance);
      assert_float_equal(window[dst+3], reference[src+3], 0.f);
      if(module->default_blendop_params->mask_mode == DEVELOP_MASK_DISABLED)
        assert_float_equal(window[dst+3], pixels[src+3], 0.f);
    }

  const float *const point = _render(pipe, x, y, 1, 1);
  for_four_channels(c)
    assert_float_equal(point[c], reference[4 * (y * W + x) + c], tolerance);
}

static void _denoise_modes(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  _load(pipe, "denoiseprofile");
  dt_dev_pixelpipe_cache_cleanup(pipe);
  assert_true(dt_dev_pixelpipe_cache_init(pipe, DT_PIPECACHE_MIN + 1));
  dt_dev_pixelpipe_iop_t *const piece = pipe->nodes->data;
  float *const a = module->get_p(module->default_params, "a");
  float *const b = module->get_p(module->default_params, "b");
  for_three_channels(c)
  {
    a[c] = .001f;
    b[c] = .0001f;
  }
  for(int i = 0; i < W * H; i++)
  {
    const float luminance = .4f + .008f * ((i * 13) % 7);
    for_three_channels(c) pixels[4*i+c] = luminance;
    pixels[4*i+3] = .125f * (i % 7);
  }

  // both denoising modes must alter the input, only variance passes it through
  for(int mode = 0; mode <= 1; mode++)
  {
    *(int *)module->get_p(module->default_params, "mode") = mode;
    dt_iop_commit_params(module, module->default_params, module->default_blendop_params, pipe, piece);
    dt_dev_pixelpipe_get_dimensions(pipe, &dev, W, H, &pipe->processed_width, &pipe->processed_height);
    const float *const result = _render(pipe, 0, 0, W, H);
    float difference = 0.f;
    for(int i = 0; i < W * H; i++)
      difference += fabsf(result[4*i] - pixels[4*i]);
    assert_true(difference > 1.f);
    if(mode == 0) memcpy(reference, result, sizeof(reference));
    else assert_memory_not_equal(reference, result, sizeof(reference));

    // a single pixel needs the full wavelet statistics or the complete patch neighborhood
    const int x = 37, y = 23;
    float sample[4];
    memcpy(sample, result + 4 * (y * W + x), sizeof(sample));
    const float *const point = _render(pipe, x, y, 1, 1);
    for_three_channels(c) assert_float_equal(point[c], sample[c], 1e-5f);
    assert_float_equal(point[3], pixels[4 * (y * W + x) + 3], 0.f);
    if(mode == 1)
    {
      assert_int_equal(piece->processed_roi_in.width, W);
      assert_int_equal(piece->processed_roi_in.height, H);

      // this patch is outside the point's spline support, but changes the noise estimate
      for(int j = 0; j < H; j++)
        for(int i = W - 48; i < W; i++)
          for_three_channels(c) pixels[4*(j*W+i)+c] = ((i + j) % 2) ? .48f : .36f;
      dt_dev_pixelpipe_cache_request(pipe, 0);
      const float changed = _render(pipe, x, y, 1, 1)[0];
      assert_true(fabsf(changed - sample[0]) > 1e-5f);
      assert_float_equal(_render(pipe, x - 1, y, 3, 1)[4], changed, 1e-5f);
      dt_dev_pixelpipe_cache_flush(pipe);
      const float *const fresh = _render(pipe, 0, 0, W, H);
      assert_float_equal(fresh[4 * (y * W + x)], changed, 1e-5f);
    }
  }
}

static const float *_full_frame(dt_dev_pixelpipe_t *pipe, const int width, const int height,
                                const float scale)
{
  dev.gui_attached = TRUE;
  dt_dev_pixelpipe_capture_observations(&dev, pipe);
  g_atomic_int_set(&pipe->status, DT_DEV_PIXELPIPE_RUNNING);
  const gboolean failed = dt_dev_pixelpipe_process(pipe, &dev, 0, 0, width, height, scale);
  dt_atomic_set_int(&pipe->shutdown, DT_DEV_PIXELPIPE_STOP_NO);
  dev.gui_attached = FALSE;
  assert_false(failed);
  assert_ptr_equal(pipe->halide, darktable.compute_backend);
  return dt_frame_pixels(pipe->frame);
}

static void _variance(void **state)
{
  dt_dev_pixelpipe_t *const pipe = dev.full.pipe;
  _load(pipe, "denoiseprofile");
  module->readout_pipe = DT_DEV_PIXELPIPE_FULL;
  module->expanded = TRUE;
  dt_dev_pixelpipe_iop_t *const piece = pipe->nodes->data;
  dt_iop_params_t *const params = module->default_params;
  *(int *)module->get_p(params, "mode") = 2;
  *(float *)module->get_p(params, "strength") = 1.f;
  *(float *)module->get_p(params, "shadows") = 0.f;
  *(gboolean *)module->get_p(params, "fix_anscombe_and_nlmeans_norm") = TRUE;
  // with zero shadows and a * 0.05 = 1 the variance transform is the identity
  float *const a = module->get_p(params, "a");
  float *const b = module->get_p(params, "b");
  a[0] = a[1] = 20.f;
  b[1] = 0.f;
  const float patch[] = { 1, 3, 4, 1,  2, 3, 3, 1,  3, 3, 1, 1,  4, 3, 8, 1 };
  memcpy(pixels, patch, sizeof(patch));
  dt_dev_pixelpipe_set_input(pipe, &dev, pixels, 2, 2, 1.f);
  dt_iop_commit_params(module, params, module->default_blendop_params, pipe, piece);
  dt_dev_pixelpipe_get_dimensions(pipe, &dev, 2, 2, &pipe->processed_width, &pipe->processed_height);
  const float *const frame = _full_frame(pipe, 2, 2, 1.f);
  float variance[3];
  assert_true(dt_dev_pixelpipe_read_result(module, variance, sizeof(variance)));
  assert_float_equal(variance[0], 5.f / 3.f, 1e-5f);
  assert_float_equal(variance[1], 0.f, 1e-5f);
  assert_float_equal(variance[2], 26.f / 3.f, 1e-5f);
  assert_memory_equal(frame, patch, sizeof(patch));

  const float *const point = _full_frame(pipe, 1, 1, 1.f);
  assert_true(dt_dev_pixelpipe_read_result(module, variance, sizeof(variance)));
  for_three_channels(c) assert_float_equal(variance[c], 0.f, 0.f);
  assert_memory_equal(point, patch, 4 * sizeof(float));

  // translating every sample leaves the variance unchanged
  for(int i = 0; i < 4; i++)
    for_three_channels(c) pixels[4*i+c] = 10000.f + .125f * patch[4*i+c];
  dt_dev_pixelpipe_cache_request(pipe, 0);
  _full_frame(pipe, 2, 2, 1.f);
  assert_true(dt_dev_pixelpipe_read_result(module, variance, sizeof(variance)));
  assert_float_equal(variance[0], 5.f / 192.f, 1e-6f);
  assert_float_equal(variance[1], 0.f, 1e-6f);
  assert_float_equal(variance[2], 26.f / 192.f, 1e-6f);
}

static void _hot_pixels(void **state)
{
  dt_dev_pixelpipe_t *const pipe = dev.full.pipe;
  dev.image_storage.flags = DT_IMAGE_S_RAW | DT_IMAGE_MONOCHROME;
  _load(pipe, "hotpixels");
  dt_dev_pixelpipe_iop_t *const piece = pipe->nodes->data;
  dt_iop_commit_params(module, module->default_params, module->default_blendop_params, pipe, piece);
  dt_dev_pixelpipe_get_dimensions(pipe, &dev, W, H, &pipe->processed_width, &pipe->processed_height);
  const size_t center = 4 * (W * (H/2) + W/2);
  for(size_t i = 0; i < G_N_ELEMENTS(pixels); i++) pixels[i] = .01f;
  for_four_channels(c) pixels[center+c] = .8f;

  uint32_t count;
  module->readout_pipe = DT_DEV_PIXELPIPE_FULL;
  module->expanded = FALSE;
  _full_frame(pipe, W, H, 1.f);
  assert_false(dt_dev_pixelpipe_read_result(module, &count, sizeof(count)));
  module->expanded = TRUE;
  const float *const frame = _full_frame(pipe, W, H, 1.f);
  assert_true(dt_dev_pixelpipe_read_result(module, &count, sizeof(count)));
  assert_int_equal(count, 1);
  assert_float_equal(frame[center], .01f, 0.f);
  assert_float_equal(pixels[center], .8f, 0.f);
  _full_frame(pipe, W/4, H/4, 1.f);
  assert_true(dt_dev_pixelpipe_read_result(module, &count, sizeof(count)));
  assert_int_equal(count, 0);
}

static void _zone_pair(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  _load(pipe, "zonesystem");
  dt_dev_pixelpipe_iop_t *const piece = pipe->nodes->data;
  dt_iop_params_t *const params = module->default_params;
  *(int *)module->get_p(params, "size") = 5;
  float *const zones = module->get_p(params, "zone");
  zones[1] = .5f;
  dt_iop_commit_params(module, params, module->default_blendop_params, pipe, piece);
  dt_dev_pixelpipe_get_dimensions(pipe, &dev, W, H, &pipe->processed_width, &pipe->processed_height);
  memset(pixels, 0, sizeof(pixels));
  for(int k = 0; k < W * H; k++) pixels[4*k] = 20.f;

  // doubling the first interval maps L=20 to L=40, crossing one zone
  const float *const result = _render(pipe, 0, 0, W, H);
  assert_float_equal(result[0], 40.f, 1e-5f);
  assert_null(piece->readout);
  assert_int_equal(piece->readout_source, DT_DEV_READOUT_PREVIEW);
  module->process(module, piece, pixels, reference, &piece->processed_roi_in, &piece->processed_roi_out);
  assert_false(piece->process_failed);
  dt_halide_buffer_t *const src = dt_halide_wrap(&piece->processed_roi_in, pixels, &piece->dsc_in);
  dt_halide_buffer_t *const dst = dt_halide_wrap(&piece->processed_roi_out, (void *)result, &piece->plan.format);
  const dt_halide_call_t call = { pipe->halide, &src->buffer, &dst->buffer };
  assert_int_equal(piece->record_readout(piece, &call), 0);
  dt_halide_free(dst);
  dt_halide_free(src);
  assert_non_null(piece->readout);
  assert_int_equal(piece->readout->components, 2);
  const float *const pair = g_bytes_get_data(piece->readout->value, NULL);
  for(int k = 0; k < W * H; k++)
  {
    assert_float_equal(reference[4*k], result[4*k], 1e-5f);
    assert_float_equal(pair[2*k], 0.f, 0.f);
    assert_float_equal(pair[2*k+1], 1.f, 0.f);
  }
}

static void _wavelet_window(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  _load(pipe, "atrous");
  dt_dev_pixelpipe_iop_t *const piece = pipe->nodes->data;
  memset(module->get_p(module->params, "y"), 0, module->get_f("y")->header.size);
  dt_iop_commit_params(module, module->params, module->blend_params, pipe, piece);
  dt_dev_pixelpipe_get_dimensions(pipe, &dev, W, H, &pipe->processed_width, &pipe->processed_height);

  // with no boost or edge weights only the residual remains. The four
  // outer taps reach a stripe 2 + 4 + 8 + 16 pixels away with weight 16^-4
  const float stripe[] = { 128.f, -64.f, 32.f, 1.f };
  const int x = 37, y = 23;
  memset(pixels, 0, sizeof(pixels));
  for(int j = 0; j < H; j++)
    memcpy(pixels + 4 * (j * W + x + 30), stripe, sizeof(stripe));

  memcpy(reference, _render(pipe, 0, 0, W, H), sizeof(reference));
  const float *const point = _render(pipe, x, y, 1, 1);
  for_four_channels(c)
  {
    assert_float_equal(point[c], stripe[c] / 65536.f, 1e-7f);
    assert_float_equal(point[c], reference[4 * (y * W + x) + c], 1e-7f);
  }
}

static void _wavelet_scales(void **state)
{
  dt_dev_pixelpipe_t *const pipe = dev.full.pipe;
  _load(pipe, "atrous");
  dt_dev_pixelpipe_iop_t *const piece = pipe->nodes->data;
  dt_iop_commit_params(module, module->default_params, module->default_blendop_params, pipe, piece);
  dt_dev_pixelpipe_get_dimensions(pipe, &dev, W, H, &pipe->processed_width, &pipe->processed_height);
  memset(pixels, 0, sizeof(pixels));

  _full_frame(pipe, W, H, 1.f);
  assert_non_null(piece->plan.info);
  assert_true(piece->resolved_size > 0);
  g_autofree void *full = g_malloc(piece->resolved_size);
  g_autofree void *half = g_malloc(piece->resolved_size);
  assert_true(dt_dev_pixelpipe_read_result(module, full, piece->resolved_size));
  assert_memory_equal(full, piece->resolved, piece->resolved_size);
  _full_frame(pipe, W/2, H/2, .5f);
  assert_true(dt_dev_pixelpipe_read_result(module, half, piece->resolved_size));
  assert_memory_equal(half, piece->resolved, piece->resolved_size);
  assert_memory_not_equal(full, half, piece->resolved_size);
}

static void _diffuse_window(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  _load(pipe, "diffuse");
  for(int k = 0; k < W * H; k++)
  {
    for_three_channels(c) pixels[4*k+c] = ((k*13 + 29*c) % 101) * .01f;
    pixels[4*k+3] = 0.f;
  }
  *(int *)module->get_p(module->default_params, "iterations") = 3;
  *(int *)module->get_p(module->default_params, "radius") = 1;
  *(float *)module->get_p(module->default_params, "first") = .25f;
  _compare(pipe, 1e-5f);
  *(float *)module->get_p(module->default_params, "threshold") = .8f;
  _compare(pipe, 1e-5f);

  // the tiler sizes every subregion using the original frame's per-pixel allowance
  dt_dev_pixelpipe_iop_t *const piece = pipe->nodes->data;
  const dt_iop_roi_t full = { 0, 0, W, H, 1.f }, half = { 0, 0, W/2, H, 1.f };
  dt_iop_roi_t padded;
  module->modify_roi_in(module, piece, &half, &padded);
  dt_develop_tiling_t frame, tile;
  module->tiling_callback(module, piece, &full, &full, &frame);
  module->tiling_callback(module, piece, &padded, &half, &tile);
  assert_true(frame.factor >= tile.factor);
}

static void _diffuse_support(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  _load(pipe, "diffuse");
  dt_dev_pixelpipe_iop_t *const piece = pipe->nodes->data;
  piece->plan.domain = (dt_iop_roi_t){ 0, 0, W, H, 1.f };
  const dt_iop_roi_t point = { W/2, H/2, 1, 1, 1.f };

  // spans of 3 and 4 both reach the fourth scale, but only the former
  // gives it negligible weight. Each step adds three taps of support
  const struct
  {
    dt_dev_pixelpipe_type_t type;
    gboolean hq;
    int span;
    float threshold;
    int radius;
  } cases[] = {
    { DT_DEV_PIXELPIPE_FULL, FALSE, 3, 0.f, 21 },
    { DT_DEV_PIXELPIPE_FULL, FALSE, 4, 0.f, 45 },
    { DT_DEV_PIXELPIPE_FULL, FALSE, 3, .5f, 45 },
    { DT_DEV_PIXELPIPE_FULL, TRUE, 3, 0.f, 45 },
    { DT_DEV_PIXELPIPE_FULL | DT_DEV_PIXELPIPE_IMAGE, FALSE, 3, 0.f, 45 },
    { DT_DEV_PIXELPIPE_EXPORT, FALSE, 3, 0.f, 45 },
  };
  for(size_t i = 0; i < G_N_ELEMENTS(cases); i++)
  {
    pipe->type = cases[i].type;
    pipe->view.late_scaling = cases[i].hq;
    *(int *)module->get_p(module->params, "radius") = cases[i].span;
    *(float *)module->get_p(module->params, "threshold") = cases[i].threshold;
    dt_iop_commit_params(module, module->params, module->blend_params, pipe, piece);
    dt_iop_roi_t input;
    module->modify_roi_in(module, piece, &point, &input);
    assert_int_equal(input.width, 1 + 2 * cases[i].radius);
  }
}

static void _filter_margin(void **state)
{
  dt_dev_pixelpipe_t *const pipe = dev.full.pipe;
  _add("atrous", 50)->multi_priority = 1;
  _load(pipe, "atrous");
  dt_dev_pixelpipe_change(pipe, &dev);
  for(GList *n = pipe->nodes; n; n = n->next)
  {
    dt_dev_pixelpipe_iop_t *const piece = n->data;
    dt_iop_module_t *const m = piece->module;
    memset(m->get_p(m->params, "y"), 0, m->get_f("y")->header.size);
    dt_iop_commit_params(m, m->params, m->blend_params, pipe, piece);
  }
  dt_dev_pixelpipe_get_dimensions(pipe, &dev, W, H, &pipe->processed_width, &pipe->processed_height);

  // two 30-pixel filters can see the stripe only with more than 40 pixels of combined support
  const int x = 63;
  memset(pixels, 0, sizeof(pixels));
  for(int y = 0; y < H; y++) pixels[4 * (y * W + x + 45)] = 100.f;
  const dt_dev_pixelpipe_iop_t *const first = pipe->nodes->data;
  const int margins[] = { 0, 40, 0, 40 };
  float values[4];
  dt_hash_t keys[4];
  for(int i = 0; i < 4; i++)
  {
    if(i == 3) dt_dev_pixelpipe_cache_flush(pipe);
    const dt_dev_render_request_t request = { .roi = { x, 45, 1, 1, 1.f }, .filter_margin = margins[i] };
    g_atomic_int_set(&pipe->status, DT_DEV_PIXELPIPE_RUNNING);
    assert_false(dt_dev_pixelpipe_render(pipe, &dev, &request));
    dt_atomic_set_int(&pipe->shutdown, DT_DEV_PIXELPIPE_STOP_NO);
    assert_ptr_equal(pipe->halide, darktable.compute_backend);
    assert_int_equal(first->plan.domain.width, W);
    assert_int_equal(first->processed_roi_in.width, margins[i] ? 81 : 121);
    values[i] = dt_frame_pixels(pipe->frame)[0];
    keys[i] = pipe->backbuf_hash;
  }
  assert_true(values[0] > 0.f);
  assert_float_equal(values[1], 0.f, 0.f);
  assert_int_not_equal(keys[0], keys[1]);
  for(int i = 0; i < 2; i++)
  {
    assert_float_equal(values[i], values[i+2], 0.f);
    assert_int_equal(keys[i], keys[i+2]);
  }
}

static void _filmic(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  _load(pipe, "filmicrgb");
  for(int i = 0; i < W * H; i++)
  {
    const gboolean clipped = i % W >= 32 && i % W < 80;
    pixels[4*i] = clipped ? 3.f : .5f;
    pixels[4*i+1] = clipped ? 2.f : .2f;
    pixels[4*i+2] = .75f;
    pixels[4*i+3] = 1.f;
  }
  *(gboolean *)module->get_p(module->default_params, "enable_highlight_reconstruction") = TRUE;
  _compare(pipe, 1e-5f);
}

static void _drago(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  _load(pipe, "globaltonemap");
  for(int i = 0; i < W * H; i++)
  {
    pixels[4*i] = i % W < 24 ? 100.f : 10.f + i % 31;
    pixels[4*i+1] = i % 13;
    pixels[4*i+2] = -2.f;
    pixels[4*i+3] = .625f;
  }
  _compare(pipe, 0.f);
  assert_float_equal(reference[4*(23*W+37)], 23.63981f, 1e-4f);
  *(float *)module->get_p(module->default_params, "detail") = .2f;
  _compare(pipe, 1e-3f);
  dt_develop_blend_init_blend_parameters(module->default_blendop_params, DEVELOP_BLEND_CS_LAB);
  module->default_blendop_params->mask_mode = DEVELOP_MASK_ENABLED;
  module->default_blendop_params->opacity = 50.f;
  _compare(pipe, 1e-3f);
}

static void _peak_lifetime(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  _load(pipe, "globaltonemap");
  dt_dev_pixelpipe_cache_cleanup(pipe);
  assert_true(dt_dev_pixelpipe_cache_init(pipe, DT_PIPECACHE_MIN + 1));
  dt_dev_pixelpipe_iop_t *const piece = pipe->nodes->data;
  for(int i = 0; i < W * H; i++)
  {
    pixels[4*i] = i % W < 24 ? 100.f : 20.f;
    pixels[4*i+1] = pixels[4*i+2] = 0.f;
    pixels[4*i+3] = 1.f;
  }
  dt_iop_commit_params(module, module->default_params, module->default_blendop_params, pipe, piece);
  dt_dev_pixelpipe_get_dimensions(pipe, &dev, W, H, &pipe->processed_width, &pipe->processed_height);
  const float first = _render(pipe, 32, 8, 32, 32)[0];
  const dt_hash_t key = piece->plan.operation;
  assert_int_equal(piece->processed_roi_in.width, W);
  assert_int_equal(piece->processed_roi_in.height, H);
  assert_float_equal(_render(pipe, 48, 8, 32, 32)[0], first, 0.f);
  assert_int_equal(piece->plan.operation, key);

  // change only the patch outside the view and explicitly refresh the source
  for(int i = 0; i < W * H; i++) pixels[4*i] = 20.f;
  dt_dev_pixelpipe_cache_request(pipe, 0);
  assert_true(_render(pipe, 48, 8, 32, 32)[0] > first);
}

static dt_iop_module_t *_after_tonemap(dt_dev_pixelpipe_t *pipe, const char *op)
{
  _load(pipe, "globaltonemap");
  dt_dev_pixelpipe_cleanup_nodes(pipe);
  dt_dev_pixelpipe_cache_cleanup(pipe);
  assert_true(dt_dev_pixelpipe_cache_init(pipe, DT_PIPECACHE_MIN + 1));
  dt_iop_module_t *const transform = _add(op, 200);
  dt_test_catalog_create_nodes(pipe, &dev);
  dt_dev_pixelpipe_iop_t *const piece = pipe->nodes->data;
  piece->process_halide = _trace_halide;
  dt_iop_commit_params(module, module->default_params, module->default_blendop_params, pipe, piece);
  for(int i = 0; i < W * H; i++)
  {
    pixels[4*i] = i % W >= W/2 ? 100.f : 20.f;
    pixels[4*i+1] = pixels[4*i+2] = 0.f;
    pixels[4*i+3] = 1.f;
  }

  return transform;
}

static void _lens_grid(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  dev.image_storage.width = W;
  dev.image_storage.height = H;
  dev.image_storage.exif_correction_type = CORRECTION_TYPE_SONY;
  dev.image_storage.exif_correction_data.sony.nc = 4;
  for(int i = 0; i < 4; i++) dev.image_storage.exif_correction_data.sony.vignetting[i] = 1024;
  _load(pipe, "lens");
  const dt_iop_roi_t window = { 23, 11, 16, 16, 1.f };
  dt_dev_pixelpipe_iop_t *const piece = pipe->nodes->data;
  *(gboolean *)module->get_p(module->params, "has_been_set") = TRUE;
  *(int *)module->get_p(module->params, "method") = 0; // embedded metadata
  *(int *)module->get_p(module->params, "md_version") = 1;
  *(int *)module->get_p(module->params, "modify_flags") = 2; // vignetting
  for(int i = 0; i < W*H*4; i++) pixels[i] = .25f;
  dt_iop_commit_params(module, module->params, module->blend_params, pipe, piece);
  dt_dev_pixelpipe_get_dimensions(pipe, &dev, W, H, &pipe->processed_width, &pipe->processed_height);
  const float *const shaded = _render(pipe, window.x, window.y, window.width, window.height);
  assert_true(shaded[0] != .25f);
  assert_memory_equal(&piece->processed_roi_in, &window, sizeof(window));

  // the same shading with explicit magnification also needs resampling
  *(float *)module->get_p(module->params, "scale_md") = 1.5f;
  dt_iop_commit_params(module, module->params, module->blend_params, pipe, piece);
  _render(pipe, window.x, window.y, window.width, window.height);
  assert_true(piece->processed_roi_in.x > window.x);
}

static void _downstream_warp(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  dt_iop_module_t *const warp = _after_tonemap(pipe, "ashift");
  dt_dev_pixelpipe_iop_t *const analysis = pipe->nodes->data;
  dt_dev_pixelpipe_iop_t *const projection = pipe->nodes->next->data;
  *(float *)warp->get_p(warp->params, "rotation") = 1.f;
  *(float *)warp->get_p(warp->params, "cr") = .4f;
  dt_iop_commit_params(warp, warp->params, warp->blend_params, pipe, projection);
  dt_dev_pixelpipe_get_dimensions(pipe, &dev, W, H, &pipe->processed_width, &pipe->processed_height);

  // changing filter support must not change the peak seen before projection
  const char *const key = "plugins/lighttable/export/pixel_interpolator_warp";
  g_autofree char *saved_filter = dt_conf_get_string(key);
  dt_conf_set_string(key, "bilinear");
  const float first = _render(pipe, 10, 10, 16, 16)[0];
  const int width = projection->processed_roi_in.width;
  assert_true(width < W/2);
  assert_int_equal(analysis->processed_roi_in.width, W);
  dt_conf_set_string(key, "lanczos3");
  const float second = _render(pipe, 10, 10, 16, 16)[0];
  dt_conf_set_string(key, saved_filter);
  assert_true(projection->processed_roi_in.width > width);
  assert_int_equal(analysis->processed_roi_in.width, W);
  assert_float_equal(first, second, 1e-4f);
}

static void _downstream_crop(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  dt_iop_module_t *const crop = _after_tonemap(pipe, "crop");
  dt_dev_pixelpipe_iop_t *const piece = pipe->nodes->data;
  // same requested pixels, different domain for the maximum
  float value[2];
  for(int i = 0; i < 2; i++)
  {
    *(float *)crop->get_p(crop->default_params, "cw") = i ? 1.f : .5f;
    dt_iop_commit_params(crop, crop->default_params, crop->default_blendop_params,
                         pipe, pipe->nodes->next->data);
    dt_dev_pixelpipe_get_dimensions(pipe, &dev, W, H, &pipe->processed_width, &pipe->processed_height);
    value[i] = _render(pipe, 0, 0, 32, 32)[0];
    assert_int_equal(piece->processed_roi_in.width, i ? W : W/2);
  }
  dt_dev_pixelpipe_cache_flush(pipe);
  const float fresh = _render(pipe, 0, 0, W, H)[0];
  assert_true(value[0] > fresh);
  assert_float_equal(value[1], fresh, 0.f);
}

#ifdef HAVE_GMIC
static void _embedded_lut(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  _load(pipe, "lut3d");
  dt_dev_pixelpipe_iop_t *const piece = pipe->nodes->data;
  memcpy(module->get_p(module->params, "filepath"), "sample.gmz", sizeof("sample.gmz"));
  memcpy(module->get_p(module->params, "lutname"), "test", sizeof("test"));
  *(int *)module->get_p(module->params, "nb_keypoints") = 8;
  uint8_t *const points = module->get_p(module->params, "c_clut");
  for(int i = 0; i < 8; i++)
    for_three_channels(c)
      points[8*c+i] = (i & (1 << c)) ? 255 : 0;

  // identically named tables map the eight cube corners to black and white
  memset(pixels, 0, sizeof(pixels));
  for(int white = 0; white <= 1; white++)
  {
    memset(points + 24, 255 * white, 24);
    dt_iop_commit_params(module, module->params, module->blend_params, pipe, piece);
    dt_dev_pixelpipe_get_dimensions(pipe, &dev, W, H, &pipe->processed_width, &pipe->processed_height);
    assert_false(dt_dev_pixelpipe_process(pipe, &dev, 0, 0, 1, 1, 1.f));
    dt_atomic_set_int(&pipe->shutdown, DT_DEV_PIXELPIPE_STOP_NO);
    assert_ptr_equal(pipe->halide, darktable.compute_backend);
    const float *const out = pipe->backbuf;
    for_three_channels(c) assert_float_equal(out[c], white, 1e-3f);
  }
}
#endif

static void _haze(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  _load(pipe, "hazeremoval");
  for(int i = 0; i < W * H; i++)
  {
    const float f = (i % W < 24 ? .8f : .2f) + .001f * (i % 113);
    pixels[4*i] = f;
    pixels[4*i+1] = f * .75f;
    pixels[4*i+2] = f * .5f;
    pixels[4*i+3] = .625f;
  }
  _compare(pipe, 1e-6f);
  assert_float_equal(reference[4*(23*W+37)], .211311f, 1e-4f);

  // old parameter blocks differ only in their trailing algorithm switches
  const struct { float strength, distance; gboolean legacy, adaptive; } edit = { .35f, .43f, TRUE, FALSE };
  for(int version = 1; version <= 3; version++)
  {
    void *params = NULL;
    int32_t size = 0;
    int next = 0;
    assert_int_equal(module->legacy_params(module, &edit, version, &params, &size, &next), 0);
    assert_int_equal(next, module->version());
    assert_int_equal(size, module->params_size);
    assert_float_equal(*(float *)module->get_p(params, "strength"), edit.strength, 0.f);
    assert_float_equal(*(float *)module->get_p(params, "distance"), edit.distance, 0.f);
    free(params);
  }
}

static void _haze_thresholds(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  _load(pipe, "hazeremoval");
  dt_iop_commit_params(module, module->default_params, module->default_blendop_params, pipe, pipe->nodes->data);
  dt_dev_pixelpipe_get_dimensions(pipe, &dev, W, H, &pipe->processed_width, &pipe->processed_height);

  // erosion leaves seven or six bright columns out of 128, either side of 5%.
  // only the first depth limit exceeds the local transmission of 14/15
  const float expected[] = { .75f - .5f / powf(.75f, .225f), 3.f / 14.f };
  for(int k = 0; k < 2; k++)
  {
    for(int i = 0; i < W * H; i++)
    {
      pixels[4*i] = pixels[4*i+1] = pixels[4*i+2] = i % W < 13 - k ? .75f : .25f;
      pixels[4*i+3] = .625f;
    }
    dt_dev_pixelpipe_cache_request(pipe, 0);
    const float *const point = _render(pipe, W/2, H/2, 1, 1);
    assert_float_equal(point[0], expected[k], 1e-5f);
    assert_float_equal(point[3], .625f, 0.f);
  }

  memset(pixels, 0, sizeof(pixels));
  dt_dev_pixelpipe_cache_request(pipe, 0);
  const float *const black = _render(pipe, W/2, H/2, 1, 1);
  for_four_channels(c)
    assert_float_equal(black[c], 0.f, 0.f);
}

static void _reconstruct(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  _load(pipe, "colorreconstruct");
  for(int i = 0; i < W * H; i++)
  {
    const gboolean bright = i % W >= 32;
    pixels[4*i] = bright ? 102.f : 96.f;
    pixels[4*i+1] = bright ? 0.f : 12.f;
    pixels[4*i+2] = bright ? 0.f : -6.f;
    pixels[4*i+3] = .625f;
  }
  _compare(pipe, 1e-4f);
  const size_t patch = 4 * (23 * W + 37);
  assert_float_equal(reference[patch+1], 12.75f, 1e-4f);
  assert_float_equal(reference[patch+2], -6.375f, 1e-4f);

  // a different spatial scale must build a different grid
  *(float *)module->get_p(module->default_params, "spatial") = 1.f;
  _compare(pipe, 1e-4f);
  assert_float_equal(reference[patch+1], 0.f, 0.f);
}

static void _sensor_grid(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  enum { width = 2 * W };
  dev.image_storage.flags = DT_IMAGE_RAW;
  dev.image_storage.buf_dsc = (dt_iop_buffer_dsc_t){
    .channels = 1, .datatype = TYPE_FLOAT, .cst = IOP_CS_RAW, .filters = 0x94949494u,
    .processed_maximum = { 1.f, 1.f, 1.f, 1.f }
  };
  module = _add("demosaic", 100);
  dt_iop_module_t *const crop = _add("crop", 200);
  dt_dev_pixelpipe_set_input(pipe, &dev, pixels, width, H, 1.f);
  dt_test_catalog_create_nodes(pipe, &dev);
  dt_dev_pixelpipe_iop_t *const piece = pipe->nodes->data;
  piece->process_halide = _trace_halide;
  for(int i = 0; i < width * H; i++) pixels[i] = ((i * 2654435761u) >> 23) / 512.f;
  const int methods[] = { 5, 1 }; // RCD pairs and AMaZE blocks on opposite sides of column 128
  for(size_t m = 0; m < G_N_ELEMENTS(methods); m++)
  {
    *(int *)module->get_p(module->params, "demosaicing_method") = methods[m];
    dt_iop_commit_params(module, module->params, module->blend_params, pipe, piece);
    for(int x = 0; x <= 1; x++)
    {
      *(float *)crop->get_p(crop->params, "cx") = (float)x / width;
      dt_iop_commit_params(crop, crop->params, crop->blend_params, pipe, pipe->nodes->next->data);
      dt_dev_pixelpipe_get_dimensions(pipe, &dev, width, H, &pipe->processed_width, &pipe->processed_height);
      // the same sensor sites and neighbors are visible through either crop
      const float *const sample = _render(pipe, 112 - x, 32, 32, 32);
      assert_int_equal(piece->processed_roi_out.x, 112);
      if(!x)
        memcpy(reference, sample, 32 * 32 * 4 * sizeof(float));
      else
        for(int k = 0; k < 32 * 32 * 4; k++)
          assert_float_equal(sample[k], reference[k], 1e-4f);
    }
  }
}

static void _bayer_highlights(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  dev.image_storage.flags = DT_IMAGE_RAW;
  _load(pipe, "highlights");
  const uint32_t filters = 0x94949494u;
  pipe->image.buf_dsc = (dt_iop_buffer_dsc_t){
    .channels = 1, .datatype = TYPE_FLOAT, .cst = IOP_CS_RAW, .filters = filters,
    .processed_maximum = { 1.f, 1.f, 1.f, 1.f }
  };
  dt_dev_pixelpipe_iop_t *const piece = pipe->nodes->data;
  *(int *)module->get_p(module->default_params, "mode") = 5; // inpaint opposed
  *(float *)module->get_p(module->default_params, "clip") = 1.f;
  dt_iop_commit_params(module, module->default_params, module->default_blendop_params, pipe, piece);
  dt_dev_pixelpipe_get_dimensions(pipe, &dev, W, H, &pipe->processed_width, &pipe->processed_height);
  for(int i = 0; i < W * H; i++) pixels[i] = .5f;
  assert_memory_equal(_render(pipe, 0, 0, W, H), pixels, W * H * sizeof(float));

  // replace pixels under the same source key. All clipped sites lie in
  // the two columns left over when dividing the sensor into 3x3 cells
  for(int y = 0; y < H; y++)
    for(int x = 0; x < W; x++)
      pixels[y * W + x] = FC(y, x, filters) == 1 ? .85f : .25f;
  for(int y = 7; y < H - 2; y += 6)
  {
    for(int dy = -1; dy <= 1; dy++)
      for(int x = W - 3; x <= W - 2; x++)
        pixels[(y + dy) * W + x] = .91f;
    pixels[y * W + W - 2] = 1.01f;
  }
  const int edge = 7 * W + W - 2;
  assert_float_equal(_render(pipe, 0, 0, W, H)[edge], 1.48232f, 1e-5f);
  for(int i = 0; i < W * H; i++) pixels[i] = .5f;
  assert_float_equal(_render(pipe, 0, 0, W, H)[edge], .5f, 0.f);

  // an interrupted calculation cannot supply the first-open clipping decision
  piece->process_halide = _cancel_highlights;
  const gboolean stopped = dt_dev_pixelpipe_process(pipe, &dev, 0, 0, W, H, 1.f);
  dt_atomic_set_int(&pipe->shutdown, DT_DEV_PIXELPIPE_STOP_NO);
  piece->process_halide = module->process_halide;
  assert_true(stopped);
  assert_null(piece->readout);
  assert_false(pipe->plan_complete);
}

static void _clipping_decision(void **state)
{
  dt_dev_pixelpipe_t *const pipe = dev.full.pipe;
  dev.image_storage.flags = DT_IMAGE_RAW;
  dev.image_storage.width = dev.image_storage.p_width = W;
  dev.image_storage.height = dev.image_storage.p_height = H;
  dev.image_storage.buf_dsc = (dt_iop_buffer_dsc_t){
    .channels = 1, .datatype = TYPE_FLOAT, .cst = IOP_CS_RAW, .filters = 0x94949494u,
    .processed_maximum = { 1.f, 1.f, 1.f, 1.f }
  };
  dt_iop_module_t *const raster = _add("rasterfile", 50);
  module = _add("highlights", 100);
  dt_iop_module_t *const demosaic = _add("demosaic", 200);
  demosaic->default_enabled = TRUE;
  dt_dev_pixelpipe_set_input(pipe, &dev, pixels, W, H, 1.f);
  dt_test_catalog_create_nodes(pipe, &dev);
  dt_dev_pixelpipe_synch_all(pipe, &dev);
  dt_dev_pixelpipe_get_dimensions(pipe, &dev, W, H, &pipe->processed_width, &pipe->processed_height);
  for(int k = 0; k < W * H; k++) pixels[k] = .5f;
  pixels[W * H / 2] = .9f;
  gboolean clipped;
  module->request_first_open = TRUE;
  dev.altered_at_load = TRUE;
  _full_frame(pipe, W, H, 1.f);
  assert_false(dt_dev_pixelpipe_read_result(module, &clipped, sizeof(clipped)));
  dev.altered_at_load = FALSE;
  for(int k = 0; k < 2; k++)
  {
    _full_frame(pipe, W, H, 1.f);
    assert_true(dt_dev_pixelpipe_read_result(module, &clipped, sizeof(clipped)));
    assert_false(clipped);
  }
  assert_true(pipe->cache.hits > 0);

  // masks after, at and before the producer all suppress its clipping decision
  pipe->view = (dt_dev_pixelpipe_view_t){ .display_owner = demosaic, .operation_display = 1 };
  _full_frame(pipe, W, H, 1.f);
  assert_int_equal(pipe->mask_display, DT_DEV_PIXELPIPE_DISPLAY_MASK);
  assert_false(dt_dev_pixelpipe_read_result(module, &clipped, sizeof(clipped)));
  pipe->view = (dt_dev_pixelpipe_view_t){ .display_owner = module, .operation_display = 4 };
  _full_frame(pipe, W, H, 1.f);
  assert_int_equal(pipe->mask_display, DT_DEV_PIXELPIPE_DISPLAY_PASSTHRU);
  assert_false(dt_dev_pixelpipe_read_result(module, &clipped, sizeof(clipped)));
  pipe->view = (dt_dev_pixelpipe_view_t){ .focus = raster };
  // the whole image skips highlights, a window needs its pass-through crop
  for(int width = W; width >= W/2; width /= 2)
  {
    _full_frame(pipe, width, H, 1.f);
    assert_int_equal(pipe->mask_display, DT_DEV_PIXELPIPE_DISPLAY_PASSTHRU);
    assert_false(dt_dev_pixelpipe_read_result(module, &clipped, sizeof(clipped)));
  }

  pipe->view = (dt_dev_pixelpipe_view_t){ 0 };
  dt_dev_pixelpipe_iop_t *const piece = pipe->nodes->next->data;
  *(float *)module->get_p(module->params, "clip") = .8f;
  dt_iop_commit_params(module, module->params, module->blend_params, pipe, piece);
  _full_frame(pipe, W, H, 1.f);
  assert_true(dt_dev_pixelpipe_read_result(module, &clipped, sizeof(clipped)));
  assert_true(clipped);

  module->request_first_open = FALSE;
  _full_frame(pipe, W, H, 1.f);
  assert_false(dt_dev_pixelpipe_read_result(module, &clipped, sizeof(clipped)));
  assert_null(piece->readout);
}

static void _linear_highlights(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  dev.image_storage.flags = DT_IMAGE_S_RAW;
  dev.image_storage.width = W;
  dev.image_storage.height = H;
  dev.image_storage.linear_response_limit = 1.f;
  _load(pipe, "highlights");
  *(int *)module->get_p(module->default_params, "mode") = 5; // inpaint opposed
  *(float *)module->get_p(module->default_params, "clip") = 1.f;

  // identical clipped patches have different neighbors in each half
  for(int y = 0; y < H; y++)
    for(int x = 0; x < W; x++)
    {
      float *const p = pixels + 4 * (y * W + x);
      const gboolean patch = !(x % 6 || y % 6);
      p[0] = patch ? 1.01f : x < W/2 ? .85f : .25f;
      p[1] = p[2] = patch ? 1.1f : x < W/2 ? .25f : .5f;
      p[3] = .625f;
    }
  _compare(pipe, 1e-5f);
  assert_float_equal(reference[0], 1.2781845f, 1e-5f);

  pipe->store_all_raster_masks = TRUE;
  _render(pipe, 0, 0, W, H);
  const dt_dev_pixelpipe_iop_t *const piece = pipe->nodes->data;
  assert_int_equal(piece->readout_source, DT_DEV_READOUT_NONE);
  assert_non_null(pipe->layers);
  const dt_dev_layer_t *const layer = pipe->layers->data;
  const float *const mask = layer->pixels;
  assert_non_null(mask);
  assert_float_equal(mask[12 * W + 12], .057802f, 1e-5f);

  pipe->store_all_raster_masks = FALSE;
  memcpy(reference, _render_scaled(pipe, 0, 0, W/2, H/2, .5f), sizeof(reference) / 4);
  const int x = 15, y = 7, w = 42, h = 29;
  const float *const window = _render_scaled(pipe, x, y, w, h, .5f);
  for(int j = 0; j < h; j++)
    for(int i = 0; i < w; i++)
      for_four_channels(c)
        assert_float_equal(window[4 * (j * w + i) + c], reference[4 * ((j+y) * W/2 + x+i) + c], 1e-5f);
}

static void _source_filter(void **state)
{
  dt_dev_pixelpipe_t *const pipe = dev.full.pipe;
  _load(pipe, "exposure");
  pipe->output.device.type = DT_COLORSPACE_LIN_REC2020;
  pipe->output.device.profile = pipe->work_profile_info->profile;
  for(int k = 0; k < W * H; k++)
  {
    for(int c = 0; c < 3; c++) pixels[4*k+c] = ((k * 43 + 17) % 71) / 71.f;
    pixels[4*k+3] = 1.f;
  }

  const char *const pref = "plugins/lighttable/export/pixel_interpolator";
  g_autofree char *original = dt_conf_get_string(pref);
  const char *const modes[] = { "bilinear", "lanczos3", "lanczos3" };
  float samples[3][W/2 * H/2 * 4] DT_ALIGNED_ARRAY;
  dt_hash_t keys[3];
  for(int i = 0; i < 3; i++)
  {
    dt_conf_set_string(pref, modes[i]);
    if(i == 2) dt_dev_pixelpipe_cache_flush(pipe);
    dt_dev_pixelpipe_change(pipe, &dev);
    g_atomic_int_set(&pipe->status, DT_DEV_PIXELPIPE_RUNNING);
    assert_false(dt_dev_pixelpipe_process(pipe, &dev, 0, 0, W/2, H/2, .5f));
    dt_atomic_set_int(&pipe->shutdown, DT_DEV_PIXELPIPE_STOP_NO);
    assert_ptr_equal(pipe->halide, darktable.compute_backend);
    memcpy(samples[i], dt_frame_pixels(pipe->frame), sizeof(samples[i]));
    keys[i] = pipe->backbuf_hash;
  }
  dt_conf_set_string(pref, original);
  assert_memory_equal(samples[1], samples[2], sizeof(samples[1]));
  assert_memory_not_equal(samples[0], samples[1], sizeof(samples[0]));
  assert_int_not_equal(keys[0], keys[1]);
  assert_int_equal(keys[1], keys[2]);
}

static dt_halide_buffer_t *_repair_plane(const dt_dev_pixelpipe_iop_t *piece, const dt_mask_id_t id)
{
  const dt_dev_drawn_t *const d = g_hash_table_lookup(piece->drawn, GINT_TO_POINTER(-id));
  assert_non_null(d);
  assert_non_null(d->value->plane);
  if(dt_halide_on_device(piece->pipe->halide)) assert_true(d->value->plane->buffer.device);
  return d->value->plane;
}

static void _clone_source(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  dev.image_storage.width = W;
  dev.image_storage.height = H;
  _load(pipe, "spots");
  dt_dev_pixelpipe_cache_cleanup(pipe);
  assert_true(dt_dev_pixelpipe_cache_init(pipe, DT_PIPECACHE_MIN + 1));
  for(int y = 0; y < H; y++)
    for(int x = 0; x < W; x++)
      for_four_channels(c) pixels[4 * (y * W + x) + c] = (float)x / W;

  dt_masks_form_t *const form = dt_masks_create(DT_MASKS_CIRCLE | DT_MASKS_CLONE);
  dt_masks_point_circle_t *const point = calloc(1, sizeof(*point));
  *point = (dt_masks_point_circle_t){ .center = { .75f, .5f }, .radius = .15f, .border = .02f };
  form->points = g_list_append(NULL, point);
  form->source[0] = .25f;
  form->source[1] = .5f;
  dt_masks_form_t *const group = dt_masks_create(DT_MASKS_GROUP);
  dev.forms = g_list_append(dev.forms, form);
  dev.forms = g_list_append(dev.forms, group);
  dt_masks_group_add_form(group, form)->opacity = 1.f;
  dt_develop_blend_params_t blend = *module->default_blendop_params;
  blend.mask_id = group->formid;
  blend.mask_mode = DEVELOP_MASK_DISABLED;
  memcpy(module->params, module->default_params, module->params_size);
  *(int *)module->get_p(module->params, "clone_algo") = 1;
  *(int *)module->get_p(module->params, "clone_id") = form->formid;
  *module->blend_params = blend;
  dt_dev_publish_edit(&dev, module);
  dt_dev_pixelpipe_change(pipe, &dev);
  dt_dev_pixelpipe_iop_t *const piece = pipe->nodes->data;
  const int center = 4 * (H/2 * W + W*3/4);
  const float before = _render(pipe, 0, 0, W, H)[center];
  const dt_hash_t op = piece->plan.operation;
  const dt_hash_t key = piece->plan.output;
  form->source[0] = .375f;
  dt_dev_pixelpipe_change(pipe, &dev);
  const float after = _render(pipe, 0, 0, W, H)[center];
  assert_int_not_equal(piece->plan.output, key);
  assert_int_not_equal(piece->plan.operation, op);
  assert_true(after > before);
  dt_dev_pixelpipe_cache_flush(pipe);
  assert_float_equal(_render(pipe, 0, 0, W, H)[center], after, 0.f);

  // the last nonzero column of a legacy spot can fall outside the scaled circle bounds
  point->border = 0.f;
  dt_dev_pixelpipe_change(pipe, &dev);
  const float edge = _render_scaled(pipe, 0, 0, 80, 60, .625f)[4 * (29 * 80 + 67)];
  assert_float_equal(_render_scaled(pipe, 67, 29, 2, 2, .625f)[0], edge, 1e-5f);

  // a second spot blends over the first but samples the original image one pixel to the right
  point->border = .02f;
  const dt_mask_id_t id = dt_masks_form_copy(&dev, form->formid);
  dt_masks_form_t *const other = dt_masks_get_from_id(&dev, id);
  other->source[0] = .75f + 1.f / W;
  dt_masks_group_add_form(group, other)->opacity = .5f;
  ((int *)module->get_p(module->params, "clone_algo"))[1] = 2;
  ((int *)module->get_p(module->params, "clone_id"))[1] = id;
  dt_dev_publish_edit(&dev, module);
  dt_dev_pixelpipe_change(pipe, &dev);
  const dt_iop_roi_t r = { W * 3/4 - 1, H/2 - 1, 1, 1, 1.f };
  const float expected = .5f * ((W * 3/8 - 1.f) / W + .75f);
  const float *const out = _render(pipe, r.x, r.y, 1, 1);
  for_four_channels(c) assert_float_equal(out[c], expected, 1e-6f);

  const dt_iop_roi_t in = piece->processed_roi_in;
  for(int i = 0; i < in.width * in.height; i++) reference[i] = (float)(in.x + i % in.width) / W;
  float mask;
  module->distort_mask(module, piece, reference, &mask, &in, &r);
  assert_false(piece->process_failed);
  assert_float_equal(mask, expected, 1e-6f);

  dt_halide_buffer_t *const original = dt_halide_ref(_repair_plane(piece, id));
  form->source[0] = .25f;
  dt_dev_pixelpipe_change(pipe, &dev);
  assert_true(_render(pipe, r.x, r.y, 1, 1)[0] < expected);
  assert_ptr_equal(_repair_plane(piece, id), original);
  ((dt_masks_point_circle_t *)other->points->data)->radius *= .5f;
  dt_dev_pixelpipe_change(pipe, &dev);
  _render(pipe, r.x, r.y, 1, 1);
  assert_ptr_not_equal(_repair_plane(piece, id), original);
  dt_halide_free(original);
}

static void _retouch_coverage(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  dev.image_storage.width = W;
  dev.image_storage.height = H;
  dt_iop_module_t *const exposure = _add("exposure", 50);
  _load(pipe, "retouch");
  dt_dev_pixelpipe_cache_cleanup(pipe);
  assert_true(dt_dev_pixelpipe_cache_init(pipe, DT_PIPECACHE_MIN + 1));
  for(int i = 0; i < W * H; i++)
    for_four_channels(c) pixels[4 * i + c] = (float)(i % W) / W;

  dt_masks_form_t *const form = dt_masks_create(DT_MASKS_CIRCLE | DT_MASKS_CLONE);
  dt_masks_point_circle_t *const point = calloc(1, sizeof(*point));
  *point = (dt_masks_point_circle_t){ .center = { .75f, .5f }, .radius = .15f, .border = .02f };
  form->points = g_list_append(NULL, point);
  form->source[0] = .25f;
  form->source[1] = .5f;
  dt_masks_form_t *const group = dt_masks_create(DT_MASKS_GROUP);
  dev.forms = g_list_append(dev.forms, form);
  dev.forms = g_list_append(dev.forms, group);
  dt_masks_group_add_form(group, form)->opacity = 1.f;
  module->blend_params->mask_id = group->formid;
  module->blend_params->mask_mode = DEVELOP_MASK_DISABLED;
  *(int *)module->get_p(module->params, "rt_forms[0].formid") = form->formid;
  *(int *)module->get_p(module->params, "rt_forms[0].algorithm") = 1; // clone
  dt_dev_publish_edit(&dev, module);
  dt_dev_pixelpipe_change(pipe, &dev);

  const dt_dev_pixelpipe_iop_t *const piece = g_list_last(pipe->nodes)->data;
  const int center = 4 * (H/2 * W + W*3/4);
  const float before = _render(pipe, 0, 0, W, H)[center];
  dt_halide_buffer_t *const original = dt_halide_ref(_repair_plane(piece, form->formid));
  const size_t bytes = sizeof(float) * original->shape[0].extent * original->shape[1].extent;
  assert_int_equal(pipe->mask_cache_size, bytes);
  *(float *)exposure->get_p(exposure->params, "exposure") = 1.f;
  dt_dev_publish_edit(&dev, exposure);
  dt_dev_pixelpipe_change(pipe, &dev);
  assert_true(_render(pipe, 0, 0, W, H)[center] > before);
  assert_ptr_equal(_repair_plane(piece, form->formid), original);
  assert_int_equal(pipe->mask_cache_size, bytes);

  memcpy(reference, _render_scaled(pipe, 0, 0, W/2, H/2, .5f), sizeof(reference) / 4);
  assert_ptr_not_equal(_repair_plane(piece, form->formid), original);
  assert_true(pipe->mask_cache_size < bytes);
  dt_halide_free(original);
  dt_dev_pixelpipe_cache_flush(pipe);
  assert_int_equal(pipe->mask_cache_size, 0);
  dt_dev_pixelpipe_cache_cleanup(pipe);
  assert_true(dt_dev_pixelpipe_cache_init(pipe, DT_PIPECACHE_MIN));
  assert_memory_equal(_render_scaled(pipe, 0, 0, W/2, H/2, .5f), reference, sizeof(reference) / 4);
  assert_int_equal(pipe->mask_cache_size, 0);
}

int main(int argc, char *argv[])
{
  const int init = dt_test_catalog_init(argc > 1 ? argv[1] : NULL);
  if(init) return init;
  const struct CMUnitTest tests[] = {
    cmocka_unit_test_setup_teardown(_framing, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_enlarge, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_mirror_axis, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_framed_crop, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_source_filter, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_clone_source, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_retouch_coverage, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_sensor_grid, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_bayer_highlights, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_clipping_decision, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_linear_highlights, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_denoise_modes, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_variance, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_hot_pixels, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_wavelet_window, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_wavelet_scales, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_diffuse_window, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_diffuse_support, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_filter_margin, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_zone_pair, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_filmic, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_drago, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_peak_lifetime, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_lens_grid, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_downstream_warp, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_downstream_crop, _setup, _teardown),
#ifdef HAVE_GMIC
    cmocka_unit_test_setup_teardown(_embedded_lut, _setup, _teardown),
#endif
    cmocka_unit_test_setup_teardown(_haze, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_haze_thresholds, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_reconstruct, _setup, _teardown)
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
