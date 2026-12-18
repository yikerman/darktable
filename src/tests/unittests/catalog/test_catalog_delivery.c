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
#include "common/iop_profile.h"
#include "control/conf.h"
#include "develop/blend.h"
#include "develop/masks.h"
#include "develop/pixelpipe.h"
#include "develop/preview_data.h"
#include "halide/kernels.h"
#include "libs/lib.h"
#include "libs/modulegroups.h"

#ifdef _WIN32
#include "win/main_wrapper.h"
#endif

static dt_develop_t dev;
static dt_develop_t *saved;
static dt_dev_pixelpipe_t pipe_data;
static dt_iop_module_t *colorin, *exposure, *agx, *colorout;
static dt_iop_module_t *balance, *curve;
static float input[8 * 8 * 4] DT_ALIGNED_ARRAY;
static float reference[8 * 8 * 4] DT_ALIGNED_ARRAY;
static int runs;

static int _count_halide(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  assert_ptr_equal(call->backend, darktable.compute_backend);
  runs++;
  return piece->module->process_halide(piece, call);
}

static dt_iop_module_t *_add(const char *op, const int order)
{
  dt_iop_module_t *const m = calloc(1, sizeof(*m));
  assert_false(dt_iop_load_module_by_so(m, dt_iop_get_module_so(op), &dev));
  m->enabled = TRUE;
  m->iop_order = order;
  dev.iop = g_list_insert_sorted(dev.iop, m, dt_sort_iop_by_order);
  return m;
}

static int _setup(void **state)
{
  saved = darktable.develop;
  dt_dev_init(&dev, TRUE);
  dev.gui_attached = FALSE;
  darktable.develop = &dev;
  dev.image_storage.id = dt_test_catalog_image("mire1.cr2");
  dev.image_storage.buf_dsc = (dt_iop_buffer_dsc_t){
    .channels = 4, .datatype = TYPE_FLOAT, .cst = IOP_CS_RGB
  };
  colorin = _add("colorin", 25);
  colorin->enabled = FALSE;
  exposure = _add("exposure", 50);
  agx = _add("agx", 100);
  balance = _add("colorbalancergb", 110);
  curve = _add("satcurvergb", 130);
  balance->enabled = curve->enabled = FALSE;
  colorout = _add("colorout", 200);
  for(int i = 0; i < 8 * 8 * 4; i++) input[i] = (i % 31 + 1) / 32.f;
  input[0] = 1.65f;
  input[1] = .003f;
  input[2] = .005f;
  dt_dev_pixelpipe_t *const pipe = &pipe_data;
  assert_true(dt_dev_pixelpipe_init_export(pipe, 8, 8, IMAGEIO_FLOAT, FALSE));
  dt_dev_pixelpipe_set_input(pipe, &dev, input, 8, 8, 1.f);
  dt_test_catalog_create_nodes(pipe, &dev);
  dt_ioppr_set_pipe_work_profile_info(&dev, pipe, DT_COLORSPACE_LIN_REC2020, "", INTENT_RELATIVE_COLORIMETRIC);
  dt_iop_commit_params(exposure, exposure->default_params, exposure->default_blendop_params,
                       pipe, dt_dev_distort_get_iop_pipe(&dev, pipe, exposure));
  *state = pipe;
  return 0;
}

static int _teardown(void **state)
{
  dt_dev_pixelpipe_cleanup(&pipe_data);
  dt_dev_cleanup(&dev);
  darktable.develop = saved;
  return 0;
}

static void _commit_output(dt_dev_pixelpipe_t *pipe, dt_colorspaces_color_profile_type_t type,
                           const float peak)
{
  *(dt_colorspaces_color_profile_type_t *)colorout->get_p(colorout->params, "type") = type;
  *(float *)colorout->get_p(colorout->params, "peak") = peak * DT_HDR_REFERENCE_WHITE_NITS;
  dt_iop_commit_params(colorout, colorout->params, colorout->default_blendop_params,
                       pipe, g_list_last(pipe->nodes)->data);
}

static void _commit_agx(dt_dev_pixelpipe_t *pipe)
{
  // use the output primaries
  *(int *)agx->get_p(agx->default_params, "base_primaries") = 0;
  dt_iop_commit_params(agx, agx->default_params, agx->default_blendop_params,
                       pipe, dt_dev_distort_get_iop_pipe(&dev, pipe, agx));
}

static void _render(dt_dev_pixelpipe_iop_t *piece)
{
  dt_dev_pixelpipe_t *const pipe = piece->pipe;
  piece->process_halide = _count_halide;
  const int before = runs;
  dt_dev_pixelpipe_get_dimensions(pipe, &dev, 8, 8, &pipe->processed_width, &pipe->processed_height);
  assert_false(dt_dev_pixelpipe_process(pipe, &dev, 0, 0, 8, 8, 1.f));
  dt_atomic_set_int(&pipe->shutdown, DT_DEV_PIXELPIPE_STOP_NO);
  assert_int_equal(runs, before + 1);
  assert_ptr_equal(pipe->halide, darktable.compute_backend);
}

static void _live_profile(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  dt_dev_pixelpipe_iop_t *const tone = dt_dev_distort_get_iop_pipe(&dev, pipe, agx);
  _commit_agx(pipe);
  _commit_output(pipe, DT_COLORSPACE_SRGB, 1.f);
  _render(tone);
  const dt_hash_t key = tone->plan.output;
  memcpy(reference, pipe->backbuf, sizeof(reference));

  // the GUI can advance while the pipe still renders its previous commit
  *(dt_colorspaces_color_profile_type_t *)colorout->get_p(colorout->params, "type") = DT_COLORSPACE_LIN_REC2020;
  _render(tone);
  assert_int_equal(key, tone->plan.output);
  assert_memory_equal(reference, pipe->backbuf, sizeof(reference));
  _commit_output(pipe, DT_COLORSPACE_LIN_REC2020, 1.f);
  _render(tone);
  assert_int_not_equal(key, tone->plan.output);
  assert_memory_not_equal(reference, pipe->backbuf, sizeof(reference));
}

static void _override(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  dt_dev_pixelpipe_iop_t *const tone = dt_dev_distort_get_iop_pipe(&dev, pipe, agx);
  const dt_color_target_t override = { .type = DT_COLORSPACE_SRGB, .intent = DT_INTENT_PERCEPTUAL };
  dt_dev_pixelpipe_set_icc(pipe, &override);
  _commit_output(pipe, DT_COLORSPACE_SRGB, 1.f);
  _commit_agx(pipe);
  _render(tone);
  const dt_hash_t key = tone->plan.output;
  const dt_hash_t upstream = tone->plan.input;
  memcpy(reference, pipe->backbuf, sizeof(reference));

  // the export override selects the primaries for tone mapping too
  _commit_output(pipe, DT_COLORSPACE_LIN_REC2020, 1.f);
  _render(tone);
  assert_int_equal(pipe->delivery.target.type, DT_COLORSPACE_SRGB);
  assert_int_equal(tone->plan.input, upstream);
  assert_int_equal(tone->plan.output, key);
  assert_memory_equal(reference, pipe->backbuf, sizeof(reference));

  const dt_color_target_t inherit = DT_COLOR_TARGET_NONE;
  dt_dev_pixelpipe_set_icc(pipe, &inherit);
  _commit_output(pipe, DT_COLORSPACE_LIN_REC2020, 1.f);
  _render(tone);
  assert_int_equal(tone->plan.input, upstream);
  assert_int_not_equal(tone->plan.output, key);
  assert_memory_not_equal(reference, pipe->backbuf, sizeof(reference));
}

static void _headroom(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  dt_dev_pixelpipe_iop_t *const tone = dt_dev_distort_get_iop_pipe(&dev, pipe, agx);
  const dt_color_target_t inherit = DT_COLOR_TARGET_NONE;
  dt_dev_pixelpipe_set_icc(pipe, &inherit);
  _commit_output(pipe, DT_COLORSPACE_PQ_REC2020, 2.f);
  _commit_agx(pipe);
  _render(tone);
  const dt_hash_t upstream = tone->plan.input;
  const dt_hash_t key = tone->plan.output;
  const dt_hash_t delivered = pipe->backbuf_hash;
  _commit_output(pipe, DT_COLORSPACE_PQ_REC2020, 5.f);
  _render(tone);
  assert_float_equal(pipe->image_headroom, 5.f, 1e-6f);
  assert_int_equal(tone->plan.input, upstream);
  assert_int_not_equal(tone->plan.output, key);
  assert_int_not_equal(pipe->backbuf_hash, delivered);
}

static void _mask_profile(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  dt_dev_pixelpipe_iop_t *const piece = dt_dev_distort_get_iop_pipe(&dev, pipe, exposure);
  dt_dev_distort_get_iop_pipe(&dev, pipe, agx)->enabled = FALSE;
  dt_dev_distort_get_iop_pipe(&dev, pipe, colorout)->enabled = FALSE;
  // the red sample crosses the luminance ramp when the committed primaries change
  dt_develop_blend_params_t blend;
  dt_develop_blend_init_blend_parameters(&blend, DEVELOP_BLEND_CS_RGB_DISPLAY);
  blend.mask_mode = DEVELOP_MASK_ENABLED | DEVELOP_MASK_CONDITIONAL;
  blend.blendif = 1u << DEVELOP_BLENDIF_GRAY_in;
  blend.blendif_parameters[0] = .38f;
  blend.blendif_parameters[1] = .42f;
  *(float *)exposure->get_p(exposure->default_params, "exposure") = 1.f;
  dt_iop_commit_params(exposure, exposure->default_params, &blend, pipe, piece);
  int *const live = colorin->get_p(colorin->params, "type_work");
  *live = DT_COLORSPACE_LIN_REC2020;
  dt_ioppr_set_pipe_work_profile_info(&dev, pipe, *live, "", INTENT_RELATIVE_COLORIMETRIC);
  _render(piece);
  const dt_hash_t key = piece->plan.output;
  memcpy(reference, pipe->backbuf, sizeof(reference));
  assert_float_equal(reference[0], 3.3f, 1e-5f);
  *live = DT_COLORSPACE_LIN_REC709;
  _render(piece);
  assert_int_equal(piece->plan.output, key);
  assert_memory_equal(pipe->backbuf, reference, sizeof(reference));
  dt_ioppr_set_pipe_work_profile_info(&dev, pipe, *live, "", INTENT_RELATIVE_COLORIMETRIC);
  _render(piece);
  assert_int_not_equal(piece->plan.output, key);
  assert_float_equal(((float *)pipe->backbuf)[0], input[0], 1e-5f);

  // the GUI can reorder an instance while its previous render finishes
  const int order = exposure->iop_order;
  exposure->iop_order = colorout->iop_order + 1;
  dt_iop_order_iccprofile_info_t mask;
  assert_true(dt_develop_blendif_init_masking_profile(piece, &mask, DEVELOP_BLEND_CS_RGB_SCENE));
  assert_int_equal(mask.type, DT_COLORSPACE_LIN_REC709);
  exposure->iop_order = order;
}

static void _create_disabled_nodes(dt_dev_pixelpipe_t *pipe)
{
  dt_test_catalog_create_nodes(pipe, &dev);
  for(GList *it = pipe->nodes; it; it = it->next)
    ((dt_dev_pixelpipe_iop_t *)it->data)->enabled = FALSE;
}

static void _proof_delivery(void **state)
{
  dt_dev_pixelpipe_t *const pipe = dev.full.pipe;
  dt_dev_pixelpipe_set_input(pipe, &dev, input, 8, 8, 1.f);
  _create_disabled_nodes(pipe);
  dt_dev_pixelpipe_iop_t *const piece = dt_dev_distort_get_iop_pipe(&dev, pipe, colorout);
  piece->enabled = TRUE;
  pipe->output.image.type = DT_COLORSPACE_SRGB;
  pipe->proof = DT_PROOF_NONE;
  pipe->gamut_warning.enabled = FALSE;
  _commit_output(pipe, DT_COLORSPACE_SRGB, 1.f);
  dt_dev_pixelpipe_get_dimensions(pipe, &dev, 8, 8, &pipe->processed_width, &pipe->processed_height);
  dt_dev_pixelpipe_plan(pipe, &dev, NULL);
  const dt_hash_t delivered = piece->plan.output;

  // a proof display has its own peak, independent of the image target
  pipe->proof.device = (dt_color_target_t){ .type = DT_COLORSPACE_DISPLAY_P3,
                                           .peak = 2.f * DT_HDR_REFERENCE_WHITE_NITS };
  _commit_output(pipe, DT_COLORSPACE_SRGB, 1.f);
  dt_dev_pixelpipe_plan(pipe, &dev, NULL);
  assert_non_null(pipe->resolved_proof.profile);
  assert_int_equal(piece->plan.output, delivered);
  assert_float_equal(pipe->resolved_proof.headroom, 2.f, 1e-6f);
  assert_float_equal(pipe->image_headroom, 1.f, 1e-6f);
  assert_int_equal(pipe->delivery.target.type, DT_COLORSPACE_SRGB);
  assert_int_equal(pipe->colorout_encoding.type, DT_COLORSPACE_SRGB);

  pipe->proof = DT_PROOF_NONE;
  pipe->gamut_warning = (dt_color_warning_t){ .enabled = TRUE, .upper = 1.f };
  _commit_output(pipe, DT_COLORSPACE_SRGB, 1.f);
  dt_dev_pixelpipe_plan(pipe, &dev, NULL);
  assert_int_not_equal(piece->plan.output, delivered);
  assert_true(dt_pipe_gamut_marks(pipe));
  const dt_hash_t marked = piece->plan.output;
  pipe->gamut_warning.upper = .95f;
  _commit_output(pipe, DT_COLORSPACE_SRGB, 1.f);
  dt_dev_pixelpipe_plan(pipe, &dev, NULL);
  assert_int_not_equal(piece->plan.output, marked);

  pipe->gamut_warning.enabled = FALSE;
  const dt_color_target_t override = { .type = DT_COLORSPACE_LIN_REC2020, .peak = DT_HDR_REFERENCE_WHITE_NITS };
  dt_dev_pixelpipe_set_icc(pipe, &override);
  _commit_output(pipe, DT_COLORSPACE_SRGB, 1.f);
  dt_dev_pixelpipe_plan(pipe, &dev, NULL);
  assert_int_not_equal(piece->plan.output, delivered);
  assert_int_equal(pipe->colorout_encoding.type, DT_COLORSPACE_LIN_REC2020);
  const dt_hash_t linear = piece->plan.output;
  pipe->gamut_warning = (dt_color_warning_t){ .enabled = TRUE, .upper = 1.f };
  _commit_output(pipe, DT_COLORSPACE_SRGB, 1.f);
  dt_dev_pixelpipe_plan(pipe, &dev, NULL);
  assert_int_equal(piece->plan.output, linear);
  assert_false(dt_pipe_gamut_marks(pipe));
  dt_dev_pixelpipe_cleanup_nodes(pipe);
}

static void _gamut_profile(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  dt_dev_pixelpipe_cleanup_nodes(pipe);
  dt_iop_module_t *const equalizer = _add("colorequal", 120);
  *(float *)balance->get_p(balance->default_params, "saturation_global") = .6f;
  *(float *)equalizer->get_p(equalizer->default_params, "sat_red") = 2.f;
  *(gboolean *)equalizer->get_p(equalizer->default_params, "use_filter") = FALSE;
  *(float *)curve->get_p(curve->default_params, "channel[0].curve[0].y") = .85f;
  _create_disabled_nodes(pipe);

  dt_iop_module_t *const modules[] = { balance, equalizer, curve };
  for(int i = 0; i < G_N_ELEMENTS(modules); i++)
  {
    dt_dev_pixelpipe_cache_cleanup(pipe);
    assert_true(dt_dev_pixelpipe_cache_init(pipe, DT_PIPECACHE_MIN + 1));
    dt_iop_module_t *const m = modules[i];
    dt_dev_pixelpipe_iop_t *const piece = dt_dev_distort_get_iop_pipe(&dev, pipe, m);
    piece->enabled = TRUE;
    dt_ioppr_set_pipe_work_profile_info(&dev, pipe, DT_COLORSPACE_LIN_REC2020, "", INTENT_RELATIVE_COLORIMETRIC);
    dt_iop_commit_params(m, m->default_params, m->default_blendop_params, pipe, piece);
    _render(piece);
    memcpy(reference, pipe->backbuf, sizeof(reference));
    if(dt_halide_on_device(pipe->halide))
    {
      // the unfiltered equalizer does not consume the filter weights
      int resident = 0;
      for(GSList *l = piece->tables; l; l = l->next)
        if(((dt_halide_buffer_t *)l->data)->buffer.device) resident++;
      assert_true(resident > 0);
      dt_iop_commit_params(m, m->default_params, m->default_blendop_params, pipe, piece);
      int kept = 0;
      for(const GSList *l = piece->tables; l; l = l->next)
      {
        const dt_halide_buffer_t *const t = l->data;
        if(t->buffer.device && !t->buffer.flags) kept++;
        assert_null(t->storage);
      }
      assert_int_equal(kept, resident);

      if(m == equalizer)
      {
        // only the saturation curve changes. The other uploaded curves remain readable
        *(float *)m->get_p(m->default_params, "sat_red") = 1.5f;
        dt_iop_commit_params(m, m->default_params, m->default_blendop_params, pipe, piece);
        int changed = 0;
        for(const GSList *l = piece->tables; l; l = l->next)
        {
          const dt_halide_buffer_t *const t = l->data;
          if(t->buffer.device && (t->buffer.flags & halide_buffer_flag_host_dirty)) changed++;
        }
        assert_int_equal(changed, 1);
        _render(piece);
        memcpy(reference, pipe->backbuf, sizeof(reference));
      }
    }

    // replay may commit colorin after this module, or change only colorin
    dt_ioppr_set_pipe_work_profile_info(&dev, pipe, DT_COLORSPACE_LIN_REC709, "", INTENT_RELATIVE_COLORIMETRIC);
    _render(piece);
    assert_memory_not_equal(pipe->backbuf, reference, sizeof(reference));
    const dt_hash_t key = piece->plan.output;
    memcpy(reference, pipe->backbuf, sizeof(reference));
    // a fresh binding with reuse disabled must give the same updated colors
    dt_dev_pixelpipe_cache_cleanup(pipe);
    assert_true(dt_dev_pixelpipe_cache_init(pipe, DT_PIPECACHE_MIN));
    dt_iop_commit_params(m, m->default_params, m->default_blendop_params, pipe, piece);
    _render(piece);
    assert_int_equal(piece->plan.output, key);
    for(GSList *l = piece->tables; l; l = l->next)
      assert_false(((dt_halide_buffer_t *)l->data)->buffer.device);
    for(int k = 0; k < G_N_ELEMENTS(reference); k++)
      assert_float_equal(((float *)pipe->backbuf)[k], reference[k], 1e-4f);
    if(m == equalizer)
    {
      dt_halide_buffer_t *const src = dt_halide_wrap(&piece->processed_roi_in, input, &piece->dsc_in);
      dt_halide_buffer_t *const dst = dt_halide_alloc(pipe->halide, &piece->processed_roi_out);
      assert_non_null(dst);
      const dt_halide_call_t call = { pipe->halide, &src->buffer, &dst->buffer };
      piece->plan.readout = TRUE;
      assert_int_equal(dt_iop_run_halide(piece, call), 0);
      assert_non_null(piece->readout);
      assert_int_equal(piece->readout->components, 3);
      assert_int_equal(g_bytes_get_size(piece->readout->value), 8 * 8 * 3 * sizeof(float));
      if(dt_halide_on_device(pipe->halide)) assert_null(dst->buffer.host);
      assert_memory_equal(dt_halide_host(dst), reference, sizeof(reference));
      dt_halide_free(dst);
      dt_halide_free(src);
    }
    piece->enabled = FALSE;
  }
}

static void _run_operation(dt_dev_pixelpipe_iop_t *piece, float *out)
{
  const dt_iop_roi_t roi = { .width = 8, .height = 8, .scale = 1.f };
  dt_halide_buffer_t *const src = dt_halide_wrap(&roi, input, &piece->dsc_in);
  dt_halide_buffer_t dst;
  dt_halide_bind(&dst, &roi, out);
  const dt_halide_call_t call = { piece->pipe->halide, &src->buffer, &dst.buffer };
  assert_int_equal(piece->process_halide(piece, &call), 0);
  assert_int_equal(halide_copy_to_host(NULL, &dst.buffer), 0);
  halide_device_free(NULL, &dst.buffer);
  dt_halide_free(src);
}

static void _check_tone_inputs(dt_dev_pixelpipe_iop_t *piece)
{
  dt_dev_pixelpipe_t *const pipe = piece->pipe;
  dt_iop_module_t *const module = piece->module;
  piece->enabled = TRUE;
  dt_iop_commit_params(module, module->default_params, module->default_blendop_params, pipe, piece);
  dt_dev_pixelpipe_get_dimensions(pipe, &dev, 8, 8, &pipe->processed_width, &pipe->processed_height);
  dt_ioppr_set_pipe_work_profile_info(&dev, pipe, DT_COLORSPACE_LIN_REC2020, "", INTENT_RELATIVE_COLORIMETRIC);
  pipe->image_headroom = 2.f;
  dt_dev_pixelpipe_plan(pipe, &dev, NULL);
  const dt_hash_t key = piece->plan.output;
  _run_operation(piece, reference);

  // another tile of the same plan must use the same curve and primaries
  float out[8 * 8 * 4] DT_ALIGNED_ARRAY;
  pipe->image_headroom = 4.f;
  dt_ioppr_set_pipe_work_profile_info(&dev, pipe, DT_COLORSPACE_LIN_REC709, "", INTENT_RELATIVE_COLORIMETRIC);
  _run_operation(piece, out);
  assert_memory_equal(out, reference, sizeof(out));

  dt_dev_pixelpipe_plan(pipe, &dev, NULL);
  assert_int_not_equal(piece->plan.output, key);
  _run_operation(piece, out);
  assert_memory_not_equal(out, reference, sizeof(out));
  pipe->image_headroom = 2.f;
  dt_ioppr_set_pipe_work_profile_info(&dev, pipe, DT_COLORSPACE_LIN_REC2020, "", INTENT_RELATIVE_COLORIMETRIC);
  dt_dev_pixelpipe_plan(pipe, &dev, NULL);
  assert_int_equal(piece->plan.output, key);
  _run_operation(piece, out);
  assert_memory_equal(out, reference, sizeof(out));
}

static void _sigmoid_inputs(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  dt_dev_pixelpipe_cleanup_nodes(pipe);
  dt_iop_module_t *const sigmoid = _add("sigmoid", 150);
  _create_disabled_nodes(pipe);
  dt_dev_pixelpipe_iop_t *const piece = dt_dev_distort_get_iop_pipe(&dev, pipe, sigmoid);
  *(int *)sigmoid->get_p(sigmoid->default_params, "base_primaries") = 1; // Rec2020
  _check_tone_inputs(piece);
}

static void _agx_inputs(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  dt_dev_pixelpipe_cleanup_nodes(pipe);
  _create_disabled_nodes(pipe);
  *(int *)agx->get_p(agx->default_params, "base_primaries") = 2; // Rec2020
  _check_tone_inputs(dt_dev_distort_get_iop_pipe(&dev, pipe, agx));
}

static void _record_operation(dt_dev_pixelpipe_iop_t *piece, float *out)
{
  assert_non_null(piece->record_readout);
  assert_false(piece->process_failed);
  dt_halide_buffer_t *const src = dt_halide_wrap(&piece->processed_roi_in, input, &piece->dsc_in);
  dt_halide_buffer_t *const dst = out ? dt_halide_wrap(&piece->processed_roi_out, out, &piece->plan.format) : NULL;
  const dt_halide_call_t call = { piece->pipe->halide, &src->buffer, dst ? &dst->buffer : NULL };
  assert_int_equal(piece->record_readout(piece, &call), 0);
  dt_halide_free(dst);
  dt_halide_free(src);
  assert_non_null(piece->readout);
}

static void _saturation_histogram(void **state)
{
  dt_dev_pixelpipe_t *const pipe = dev.preview_pipe;
  dt_dev_pixelpipe_set_input(pipe, &dev, input, 8, 8, 1.f);
  _create_disabled_nodes(pipe);
  dt_ioppr_set_pipe_work_profile_info(&dev, pipe, DT_COLORSPACE_LIN_REC2020, "", INTENT_RELATIVE_COLORIMETRIC);
  dt_dev_pixelpipe_iop_t *const piece = dt_dev_distort_get_iop_pipe(&dev, pipe, curve);
  piece->enabled = TRUE;
  dt_iop_commit_params(curve, curve->default_params, curve->default_blendop_params, pipe, piece);
  dt_dev_pixelpipe_get_dimensions(pipe, &dev, 8, 8, &pipe->processed_width, &pipe->processed_height);
  dt_dev_pixelpipe_plan(pipe, &dev, NULL);
  _run_operation(piece, reference);
  assert_null(piece->readout);

  float out[8 * 8 * 4] DT_ALIGNED_ARRAY;
  piece->plan.readout = TRUE;
  _run_operation(piece, out);
  assert_memory_equal(out, reference, sizeof(out));
  assert_null(piece->readout);
  assert_int_equal(piece->readout_source, DT_DEV_READOUT_PREVIEW_INPUT);
  _record_operation(piece, NULL);
  const float *const bins = g_bytes_get_data(piece->readout->value, NULL);
  float total = 0.f;
  for(size_t k = 0; k < piece->readout->width; k++) total += bins[k];
  assert_float_equal(total, 64.f, 0.f);
}

static void _saturation_window(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  dt_dev_pixelpipe_cleanup_nodes(pipe);
  _create_disabled_nodes(pipe);
  dt_ioppr_set_pipe_work_profile_info(&dev, pipe, DT_COLORSPACE_LIN_REC2020, "", INTENT_RELATIVE_COLORIMETRIC);
  dt_dev_pixelpipe_iop_t *const piece = dt_dev_distort_get_iop_pipe(&dev, pipe, curve);
  piece->enabled = TRUE;
  *(int *)curve->get_p(curve->params, "formula") = 1; // darktable UCS
  *(float *)curve->get_p(curve->params, "channel[0].curve[0].y") = .7f;
  *(gboolean *)curve->get_p(curve->params, "use_guided_filter") = TRUE;
  *(float *)curve->get_p(curve->params, "gf_radius") = 1.f;
  *(float *)curve->get_p(curve->params, "noise_protection") = .5f;
  dt_iop_commit_params(curve, curve->params, curve->default_blendop_params, pipe, piece);
  _render(piece);
  memcpy(reference, pipe->backbuf, sizeof(reference));

  // one pixel needs two box-filter radii and the adjacent confidence samples
  assert_false(dt_dev_pixelpipe_process(pipe, &dev, 4, 4, 1, 1, 1.f));
  dt_atomic_set_int(&pipe->shutdown, DT_DEV_PIXELPIPE_STOP_NO);
  assert_ptr_equal(pipe->halide, darktable.compute_backend);
  assert_int_equal(piece->processed_roi_in.x, 1);
  assert_int_equal(piece->processed_roi_in.y, 1);
  assert_int_equal(piece->processed_roi_in.width, 7);
  assert_int_equal(piece->processed_roi_in.height, 7);
  for_four_channels(c)
    assert_float_equal(((float *)pipe->backbuf)[c], reference[4 * (4 * 8 + 4) + c], 1e-4f);
}

static uint32_t _quick_access(dt_lib_module_t *panel)
{
  return DT_MODULEGROUP_BASICS;
}

static void _operation_display(void **state)
{
  dt_dev_pixelpipe_t *const pipe = dev.full.pipe;
  dt_iop_module_t *const zones = _add("colorzones", 140);
  dt_dev_pixelpipe_set_input(pipe, &dev, input, 8, 8, 1.f);
  _create_disabled_nodes(pipe);
  dt_ioppr_set_pipe_work_profile_info(&dev, pipe, DT_COLORSPACE_LIN_REC2020, "", INTENT_RELATIVE_COLORIMETRIC);
  dt_dev_pixelpipe_iop_t *const rgb = dt_dev_distort_get_iop_pipe(&dev, pipe, balance);
  rgb->enabled = TRUE;
  dt_iop_commit_params(balance, balance->default_params, balance->default_blendop_params, pipe, rgb);
  pipe->view = (dt_dev_pixelpipe_view_t){ .focus = balance, .display_owner = balance, .dpi_factor = 1.0 };
  dt_dev_pixelpipe_plan(pipe, &dev, NULL);
  const dt_hash_t plain = rgb->plan.output;

  // only an active overlay depends on the checkerboard's size in pixels
  const char *const size = "plugins/darkroom/colorbalancergb/checker/size";
  dt_conf_set_int(size, 2);
  dt_conf_set_float("plugins/darkroom/colorbalancergb/checker1/red", 1.f);
  dt_conf_set_float("plugins/darkroom/colorbalancergb/checker2/red", 0.f);
  pipe->view.operation_display = 3;
  dt_dev_pixelpipe_plan(pipe, &dev, NULL);
  const dt_hash_t small = rgb->plan.operation;
  dt_conf_set_int(size, 4);
  _run_operation(rgb, reference);
  dt_dev_pixelpipe_plan(pipe, &dev, NULL);
  const dt_hash_t large = rgb->plan.operation;
  assert_int_not_equal(small, large);
  float out[8 * 8 * 4] DT_ALIGNED_ARRAY;
  _run_operation(rgb, out);
  assert_memory_not_equal(reference, out, sizeof(out));
  dt_conf_set_int(size, 2);
  pipe->view.dpi_factor = 2.0;
  dt_dev_pixelpipe_plan(pipe, &dev, NULL);
  assert_int_equal(rgb->plan.operation, large);

  // switching tabs while a mask is visible changes the requested curve
  dt_dev_pixelpipe_iop_t *const lab = dt_dev_distort_get_iop_pipe(&dev, pipe, zones);
  lab->enabled = TRUE;
  *(int *)zones->get_p(zones->default_params, "channel") = 0; // select by lightness
  *(float *)zones->get_p(zones->default_params, "curve[0][0].x") = input[0] / 100.f;
  *(float *)zones->get_p(zones->default_params, "curve[0][0].y") = .75f;
  dt_iop_commit_params(zones, zones->default_params, zones->default_blendop_params, pipe, lab);
  // quick access can select an operation's display without blend focus
  dt_lib_module_t panel = { 0 };
  dev.proxy.modulegroups.module = &panel;
  dev.proxy.modulegroups.get_activated = _quick_access;
  dev.gui_attached = TRUE;
  dev.gui_module = zones;
  zones->request_operation_display = 3;
  dt_dev_pixelpipe_capture_view(&dev, pipe);
  zones->request_operation_display = 0;
  dev.gui_module = NULL;
  dev.gui_attached = FALSE;
  dev.proxy.modulegroups.module = NULL;
  dev.proxy.modulegroups.get_activated = NULL;
  pipe->view = pipe->requested_view;
  assert_null(pipe->view.focus);
  dt_dev_pixelpipe_plan(pipe, &dev, NULL);
  assert_int_equal(lab->plan.display, 3);
  assert_int_equal(rgb->plan.display, 0);
  assert_int_equal(rgb->plan.output, plain);
  const dt_hash_t hue = lab->plan.operation;
  pipe->mask_display = DT_DEV_PIXELPIPE_DISPLAY_NONE;
  pipe->bypass_blendif = FALSE;
  _run_operation(lab, out);
  assert_int_equal(pipe->mask_display, DT_DEV_PIXELPIPE_DISPLAY_MASK);
  assert_true(pipe->bypass_blendif);
  assert_memory_equal(out, input, 3 * sizeof(float));
  assert_float_equal(out[3], 0.f, 1e-4f);

  pipe->view.operation_display = 1;
  dt_dev_pixelpipe_plan(pipe, &dev, NULL);
  assert_int_not_equal(lab->plan.operation, hue);
  _run_operation(lab, out);
  assert_memory_equal(out, input, 3 * sizeof(float));
  assert_float_equal(out[3], 1.f, 1e-3f);

  pipe->view.operation_display = 0;
  pipe->mask_display = DT_DEV_PIXELPIPE_DISPLAY_NONE;
  pipe->bypass_blendif = FALSE;
  dt_dev_pixelpipe_plan(pipe, &dev, NULL);
  _run_operation(lab, out);
  assert_int_equal(pipe->mask_display, DT_DEV_PIXELPIPE_DISPLAY_NONE);
  assert_false(pipe->bypass_blendif);
  assert_float_equal(out[3], input[3], 0.f);
  pipe->view = (dt_dev_pixelpipe_view_t){ 0 };
  dt_dev_pixelpipe_cleanup_nodes(pipe);
}

static void _run_retouch(dt_dev_pixelpipe_iop_t *piece, const int display, float *out)
{
  dt_dev_pixelpipe_t *const pipe = piece->pipe;
  pipe->view = (dt_dev_pixelpipe_view_t){ .display_owner = piece->module, .operation_display = display };
  pipe->mask_display = DT_DEV_PIXELPIPE_DISPLAY_NONE;
  pipe->bypass_blendif = FALSE;
  dev.gui_attached = TRUE;
  dt_dev_pixelpipe_plan(pipe, &dev, NULL);
  dev.gui_attached = FALSE;
  assert_true(piece->plan.readout);
  g_clear_pointer(&piece->readout, dt_dev_readout_free);
  _run_operation(piece, out);
  _record_operation(piece, out);
}

static void _retouch_preview(void **state)
{
  dt_dev_pixelpipe_t *const pipe = dev.full.pipe;
  dt_iop_module_t *const retouch = _add("retouch", 145);
  dt_dev_pixelpipe_set_input(pipe, &dev, input, 8, 8, 1.f);
  _create_disabled_nodes(pipe);
  dt_ioppr_set_pipe_work_profile_info(&dev, pipe, DT_COLORSPACE_LIN_REC2020, "", INTENT_RELATIVE_COLORIMETRIC);
  dt_dev_pixelpipe_iop_t *const piece = dt_dev_distort_get_iop_pipe(&dev, pipe, retouch);
  piece->enabled = TRUE;
  dt_masks_form_t *const form = dt_masks_create(DT_MASKS_CIRCLE | DT_MASKS_NON_CLONE);
  dt_masks_point_circle_t *const point = calloc(1, sizeof(*point));
  *point = (dt_masks_point_circle_t){ .center = { .5f, .5f }, .radius = .35f, .border = .02f };
  form->points = g_list_append(NULL, point);
  dt_masks_form_t *const group = dt_masks_create(DT_MASKS_GROUP);
  pipe->forms = g_list_append(pipe->forms, form);
  pipe->forms = g_list_append(pipe->forms, group);
  dt_masks_group_add_form(group, form)->opacity = .5f;
  dt_develop_blend_params_t blend = *retouch->default_blendop_params;
  blend.mask_id = group->formid;
  dt_iop_params_t *const params = retouch->default_params;
  *(int *)retouch->get_p(params, "num_scales") = 3;
  *(int *)retouch->get_p(params, "curr_scale") = 1;
  *(int *)retouch->get_p(params, "rt_forms[0].formid") = form->formid;
  *(int *)retouch->get_p(params, "rt_forms[0].scale") = 1;
  *(int *)retouch->get_p(params, "rt_forms[0].algorithm") = 4; // fill
  dt_iop_commit_params(retouch, params, &blend, pipe, piece);
  dt_dev_pixelpipe_get_dimensions(pipe, &dev, 8, 8, &pipe->processed_width, &pipe->processed_height);

  // a selected scale alone must not measure levels on the reconstructed image
  enum { scale = 1, mask = 2, auto_levels = 8 };
  _run_retouch(piece, 0, reference);
  GBytes *const plain = g_bytes_ref(piece->readout->value);
  assert_float_equal(reference[0], input[0], 1e-6f);

  // quick access can combine a scale and a half-opacity shape without blend focus
  _run_retouch(piece, scale, reference);
  assert_true(pipe->bypass_blendif);
  assert_int_equal(pipe->mask_display, DT_DEV_PIXELPIPE_DISPLAY_PASSTHRU);
  assert_true(g_bytes_equal(plain, piece->readout->value));
  float out[8 * 8 * 4] DT_ALIGNED_ARRAY;
  _run_retouch(piece, scale | mask | auto_levels, out);
  assert_true(pipe->bypass_blendif);
  assert_int_equal(pipe->mask_display, DT_DEV_PIXELPIPE_DISPLAY_MASK);
  assert_false(g_bytes_equal(plain, piece->readout->value));
  assert_true(fabsf(out[0] - reference[0]) > .01f);
  assert_float_equal(out[4 * (4 * 8 + 4) + 3], .5f, 1e-6f);

  // 8x8 supports two scales. A request for the third must not measure the second
  *(int *)retouch->get_p(params, "curr_scale") = 3;
  dt_iop_commit_params(retouch, params, &blend, pipe, piece);
  dt_dev_pixelpipe_get_dimensions(pipe, &dev, 8, 8, &pipe->processed_width, &pipe->processed_height);
  _run_retouch(piece, scale | auto_levels, out);
  assert_true(g_bytes_equal(plain, piece->readout->value));
  g_bytes_unref(plain);
  pipe->view = (dt_dev_pixelpipe_view_t){ 0 };
  pipe->mask_display = DT_DEV_PIXELPIPE_DISPLAY_NONE;
  pipe->bypass_blendif = FALSE;
  dt_dev_pixelpipe_cleanup_nodes(pipe);
}

static void _raw_clipping(void **state)
{
  dt_dev_pixelpipe_t *const pipe = dev.full.pipe;
  dt_iop_module_t *const marker = _add("rawoverexposed", 300);
  dt_dev_pixelpipe_set_input(pipe, &dev, NULL, 8, 8, 1.f);
  pipe->image.buf_dsc = (dt_iop_buffer_dsc_t){
    .channels = 1, .cst = IOP_CS_RAW, .datatype = TYPE_UINT16, .filters = 0x94949494u,
    .rawprepare.raw_white_point = 16383
  };
  _create_disabled_nodes(pipe);
  dt_dev_pixelpipe_iop_t *const piece = g_list_last(pipe->nodes)->data;

  // a zero threshold marks every sensor sample, even the masked borders
  dev.rawoverexposed.enabled = TRUE;
  dev.rawoverexposed.mode = DT_DEV_RAWOVEREXPOSED_MODE_MARK_SOLID;
  dev.rawoverexposed.threshold = 0.f;
  dev.rawoverexposed.colorscheme = DT_DEV_RAWOVEREXPOSED_RED;
  dev.gui_attached = TRUE;
  dt_iop_commit_params(marker, marker->params, marker->default_blendop_params, pipe, piece);
  dev.gui_attached = FALSE;
  dt_dev_pixelpipe_get_dimensions(pipe, &dev, 8, 8, &pipe->processed_width, &pipe->processed_height);
  assert_ptr_equal(dt_dev_pixelpipe_plan(pipe, &dev, NULL), piece);
  const dt_hash_t red = piece->plan.output;
  dev.rawoverexposed.colorscheme = DT_DEV_RAWOVEREXPOSED_GREEN;
  dt_dev_pixelpipe_plan(pipe, &dev, NULL);
  assert_int_equal(piece->plan.output, red);
  // the fixture omits the intervening demosaic and display transforms
  const dt_iop_buffer_dsc_t rgb = { .channels = 4, .datatype = TYPE_FLOAT, .cst = IOP_CS_RGB };
  const dt_iop_roi_t roi = { .width = 8, .height = 8, .scale = 1.f };
  piece->dsc_in = piece->plan.format = rgb;
  marker->process(marker, piece, input, reference, &roi, &roi);
  assert_false(piece->process_failed);
  for(int k = 0; k < 8 * 8 * 4; k += 4)
  {
    assert_float_equal(reference[k], 1.f, 0.f);
    assert_float_equal(reference[k + 1], 0.f, 0.f);
    assert_float_equal(reference[k + 3], input[k + 3], 0.f);
  }
  if(dt_halide_on_device(pipe->halide))
  {
    float out[8 * 8 * 4] DT_ALIGNED_ARRAY;
    _run_operation(piece, out);
    assert_memory_equal(out, reference, sizeof(out));
  }
  dev.gui_attached = TRUE;
  dt_iop_commit_params(marker, marker->params, marker->default_blendop_params, pipe, piece);
  dev.gui_attached = FALSE;
  dt_dev_pixelpipe_plan(pipe, &dev, NULL);
  assert_int_not_equal(piece->plan.output, red);
  piece->dsc_in = piece->plan.format = rgb;
  marker->process(marker, piece, input, reference, &roi, &roi);
  assert_float_equal(reference[0], 0.f, 0.f);
  assert_float_equal(reference[1], 1.f, 0.f);
}

int main(int argc, char *argv[])
{
  const int init = dt_test_catalog_init(argc > 1 ? argv[1] : NULL);
  if(init) return init;
  const struct CMUnitTest tests[] = {
    cmocka_unit_test(_live_profile),
    cmocka_unit_test(_override),
    cmocka_unit_test(_headroom),
    cmocka_unit_test(_proof_delivery),
    cmocka_unit_test(_mask_profile),
    cmocka_unit_test(_saturation_histogram),
    cmocka_unit_test(_saturation_window),
    cmocka_unit_test(_operation_display),
    cmocka_unit_test(_retouch_preview),
    cmocka_unit_test(_gamut_profile),
    cmocka_unit_test(_sigmoid_inputs),
    cmocka_unit_test(_agx_inputs),
    cmocka_unit_test(_raw_clipping)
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
