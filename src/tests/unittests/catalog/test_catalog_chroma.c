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

int main(int argc, char *argv[])
{
  const struct CMUnitTest tests[] = {
    cmocka_unit_test(_rebuild),
    cmocka_unit_test(_eligibility)
  };
  return cmocka_run_group_tests(tests, _setup, _teardown);
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
