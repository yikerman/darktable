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
#include "common/chromatic_adaptation.h"
#include "common/illuminants.h"
#include "develop/blend.h"
#include "develop/pixelpipe.h"

#ifdef _WIN32
#include "win/main_wrapper.h"
#endif

static dt_develop_t dev;
static dt_iop_module_t *base;
static dt_iop_module_t candidate;
static dt_develop_t *saved;

static int _setup(void **state)
{
  if(dt_test_catalog_setup(state)) return -1;
  saved = darktable.develop;
  dt_dev_init(&dev, FALSE);
  darktable.develop = &dev;
  dt_dev_load_image(&dev, dt_test_catalog_image("mire1.cr2"));
  base = dt_iop_get_module_by_op_priority(dev.iop, "channelmixerrgb", 0);
  assert_non_null(base);
  assert_false(dt_iop_load_module_by_so(&candidate, base->so, &dev));
  candidate.multi_priority = 1;
  candidate.iop_order = base->iop_order + 1;
  base->enabled = TRUE;
  base->blend_params->mask_mode = DEVELOP_MASK_DISABLED;
  *(int *)base->get_p(base->params, "illuminant") = DT_ILLUMINANT_D;
  *(int *)base->get_p(base->params, "adaptation") = DT_ADAPTATION_CAT16;
  return 0;
}

static int _teardown(void **state)
{
  dt_iop_cleanup_module(&candidate);
  dt_dev_cleanup(&dev);
  darktable.develop = saved;
  return dt_test_catalog_teardown(state);
}

static int _default(void)
{
  dt_iop_reload_defaults(&candidate);
  return *(int *)candidate.get_p(candidate.params, "adaptation");
}

static void _rebuild(void **state)
{
  dt_dev_pixelpipe_t pipe = { 0 };
  dt_dev_pixelpipe_iop_t piece = { .module = base, .pipe = &pipe };
  base->init_pipe(base, &pipe, &piece);
  base->cleanup_pipe(base, &pipe, &piece);
  assert_int_equal(_default(), DT_ADAPTATION_RGB);
}

static void _eligibility(void **state)
{
  base->enabled = FALSE;
  assert_int_not_equal(_default(), DT_ADAPTATION_RGB);
  base->enabled = TRUE;
  base->blend_params->mask_mode = DEVELOP_MASK_ENABLED | DEVELOP_MASK_MASK;
  assert_int_not_equal(_default(), DT_ADAPTATION_RGB);
  base->blend_params->mask_mode = DEVELOP_MASK_DISABLED;
  *(int *)base->get_p(base->params, "adaptation") = DT_ADAPTATION_RGB;
  assert_int_not_equal(_default(), DT_ADAPTATION_RGB);
  *(int *)base->get_p(base->params, "illuminant") = DT_ILLUMINANT_FROM_WB;
  assert_int_equal(_default(), DT_ADAPTATION_RGB);
  base->iop_order = INT_MAX;
  assert_int_not_equal(_default(), DT_ADAPTATION_RGB);
}

static void _plan_format(dt_dev_pixelpipe_iop_t *piece)
{
  piece->plan.format = piece->dsc_in;
  piece->module->output_format(piece->module, piece->pipe, piece, &piece->plan.format);
}

static void _white_balance(void **state)
{
  dt_iop_module_t *const wb = dt_iop_get_module_by_op_priority(dev.iop, "temperature", 0);
  assert_non_null(wb);
  dt_dev_pixelpipe_t pipe = { .wb.coeffs = { 2.f, 0.5f, 4.f, 1.f } };
  dt_dev_pixelpipe_iop_t piece = {
    .module = wb, .pipe = &pipe, .enabled = TRUE, .colors = 4, .process_halide = wb->process_halide,
    .dsc_in = { .channels = 4, .datatype = TYPE_FLOAT, .cst = IOP_CS_RGB,
                .processed_maximum = { 4.f, 8.f, 1.f, 1.f } }
  };
  const dt_iop_roi_t roi = { .width = 2, .height = 2, .scale = 1.f };
  const float input[16] DT_ALIGNED_ARRAY = { 4.f, 8.f, 1.f, 1.f };
  const float expected[4] = { 8.f, 4.f, 4.f, 1.f };
  float output[16] DT_ALIGNED_ARRAY;

  _plan_format(&piece);
  assert_true(piece.plan.format.temperature.enabled);
  assert_memory_equal(piece.plan.format.temperature.coeffs, pipe.wb.coeffs, sizeof(expected));
  assert_memory_equal(piece.plan.format.processed_maximum, expected, sizeof(expected));
  for(int i = 0; i < 2; i++)
  {
    wb->process(wb, &piece, input, output, &roi, &roi);
    assert_false(piece.process_failed);
    assert_memory_equal(output, expected, sizeof(expected));
    assert_memory_equal(piece.plan.format.processed_maximum, expected, sizeof(expected));
    assert_false(piece.dsc_in.temperature.enabled);
  }
}

static void _sensor_phase(void **state)
{
  dt_iop_module_t *const raw = dt_iop_get_module_by_op_priority(dev.iop, "rawprepare", 0);
  assert_non_null(raw);
  dt_dev_pixelpipe_t pipe = { .image.flags = DT_IMAGE_RAW };
  dt_dev_pixelpipe_iop_t piece = {
    .module = raw, .pipe = &pipe, .enabled = TRUE, .iscale = 1.f,
    .processed_roi_in = { .scale = 0.5f },
    .dsc_in = { .channels = 1, .datatype = TYPE_UINT16, .cst = IOP_CS_RAW,
                .filters = 0x94949494 }
  };
  *(int *)raw->get_p(raw->params, "left") = 6;
  *(int *)raw->get_p(raw->params, "top") = 4;
  raw->init_pipe(raw, &pipe, &piece);
  pipe.image.buf_dsc = piece.dsc_in;
  raw->commit_params(raw, raw->params, &pipe, &piece);
  _plan_format(&piece);
  // cropping three columns and two rows at this scale turns RGGB into GRBG
  assert_int_equal(piece.plan.format.filters, 0x61616161);
  assert_int_equal(piece.plan.format.datatype, TYPE_FLOAT);
  for_four_channels(c) assert_float_equal(piece.plan.format.processed_maximum[c], 1.f, 0.f);

  piece.dsc_in.filters = 9;
  piece.dsc_in.xtrans[2][3] = 2;
  piece.dsc_in.xtrans[1][2] = 1;
  pipe.image.buf_dsc = piece.dsc_in;
  _plan_format(&piece);
  assert_int_equal(piece.plan.format.filters, 9);
  assert_int_equal(piece.plan.format.xtrans[0][0], 2);
  assert_int_equal(piece.plan.format.xtrans[5][5], 1);
  raw->cleanup_pipe(raw, &pipe, &piece);
}

static void _check_levels(const gboolean mosaic)
{
  dt_iop_module_t *const highlights = dt_iop_get_module_by_op_priority(dev.iop, "highlights", 0);
  dt_iop_module_t *const invert = dt_iop_get_module_by_op_priority(dev.iop, "invert", 0);
  assert_non_null(highlights);
  assert_non_null(invert);
  dt_dev_pixelpipe_t pipe = { .image.flags = mosaic ? DT_IMAGE_RAW : DT_IMAGE_S_RAW };
  dt_dev_pixelpipe_iop_t piece = {
    .module = highlights, .pipe = &pipe, .enabled = TRUE,
    .dsc_in = { .channels = mosaic ? 1 : 4, .datatype = TYPE_FLOAT,
                .cst = mosaic ? IOP_CS_RAW : IOP_CS_RGB, .filters = mosaic ? 0x94949494 : 0,
                .processed_maximum = { 2.f, 4.f, 3.f, 1.f } }
  };
  pipe.image.buf_dsc = piece.dsc_in;
  highlights->init_pipe(highlights, &pipe, &piece);
  *(int *)highlights->get_p(highlights->params, "mode") = 0; // clip
  highlights->commit_params(highlights, highlights->params, &pipe, &piece);
  _plan_format(&piece);
  for_three_channels(c) assert_float_equal(piece.plan.format.processed_maximum[c], mosaic ? 4.f : 2.f, 0.f);
  *(int *)highlights->get_p(highlights->params, "mode") = 5; // opposed
  highlights->commit_params(highlights, highlights->params, &pipe, &piece);
  _plan_format(&piece);
  assert_memory_equal(piece.plan.format.processed_maximum, piece.dsc_in.processed_maximum,
                      sizeof(piece.dsc_in.processed_maximum));
  highlights->cleanup_pipe(highlights, &pipe, &piece);

  piece.module = invert;
  invert->init_pipe(invert, &pipe, &piece);
  invert->commit_params(invert, invert->params, &pipe, &piece);
  _plan_format(&piece);
  for_four_channels(c)
    assert_float_equal(piece.plan.format.processed_maximum[c], mosaic ? 1.f : piece.dsc_in.processed_maximum[c], 0.f);
  invert->cleanup_pipe(invert, &pipe, &piece);
}

static void _clip_levels(void **state)
{
  _check_levels(TRUE);
  _check_levels(FALSE);
}

int main(int argc, char *argv[])
{
  const struct CMUnitTest tests[] = {
    cmocka_unit_test(_rebuild),
    cmocka_unit_test(_eligibility),
    cmocka_unit_test(_white_balance),
    cmocka_unit_test(_sensor_phase),
    cmocka_unit_test(_clip_levels)
  };
  return cmocka_run_group_tests(tests, _setup, _teardown);
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
