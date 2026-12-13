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
#include "develop/frame.h"
#include "develop/pixelpipe.h"
#include "gui/color_picker_proxy.h"
#include "libs/colorpicker.h"
#include "libs/lib.h"

#ifdef _WIN32
#include "win/main_wrapper.h"
#endif

static dt_develop_t dev;
static dt_iop_module_t *exposure;
static dt_develop_t *saved_dev;
static dt_lib_t *saved_lib;
static dt_lib_t lib;
static dt_colorpicker_sample_t sample = { .point = { .5f, .5f }, .pick_output = TRUE };
static dt_iop_color_picker_t picker;
static float pixels[8 * 8 * 4] DT_ALIGNED_ARRAY;
static gboolean interrupt;

static void _process(dt_iop_module_t *self, dt_dev_pixelpipe_iop_t *piece,
                     const void *input, void *output,
                     const dt_iop_roi_t *roi_in, const dt_iop_roi_t *roi_out)
{
  self->process_plain(self, piece, input, output, roi_in, roi_out);
  if(interrupt) dt_dev_invalidate_preview(self->dev);
}

static int _setup(void **state)
{
  if(dt_test_catalog_setup(state)) return -1;
  saved_dev = darktable.develop;
  saved_lib = darktable.lib;
  dt_dev_init(&dev, TRUE);
  dev.gui_attached = FALSE;
  exposure = calloc(1, sizeof(*exposure));
  assert_false(dt_iop_load_module_by_so(exposure, dt_iop_get_module_so("exposure"), &dev));
  exposure->enabled = TRUE;
  exposure->expanded = TRUE;
  exposure->process = _process;
  exposure->request_histogram = DT_REQUEST_ON | DT_REQUEST_EXPANDED;
  dev.iop = g_list_append(NULL, exposure);
  dev.image_storage.id = dt_test_catalog_image("mire1.cr2");
  dev.image_storage.buf_dsc = (dt_iop_buffer_dsc_t){
    .channels = 4, .datatype = TYPE_FLOAT, .cst = IOP_CS_RGB
  };
  darktable.develop = &dev;
  darktable.lib = &lib;
  dev.gui_attached = TRUE;
  dt_dev_pixelpipe_t *const pipe = dev.preview_pipe;
  dt_dev_pixelpipe_set_input(pipe, &dev, pixels, 8, 8, 1.f);
  dt_dev_pixelpipe_create_nodes(pipe, &dev);
  dt_dev_pixelpipe_iop_t *const piece = pipe->nodes->data;
  exposure->commit_params(exposure, exposure->default_params, pipe, piece);
  piece->request_histogram = DT_REQUEST_ON;
  *state = pipe;
  return 0;
}

static int _teardown(void **state)
{
  darktable.lib = saved_lib;
  darktable.develop = saved_dev;
  dt_dev_cleanup(&dev);
  return dt_test_catalog_teardown(state);
}

static void _attempt(dt_dev_pixelpipe_t *pipe, const float value, const gboolean cancel)
{
  for(size_t i = 0; i < G_N_ELEMENTS(pixels); i++) pixels[i] = value;
  interrupt = cancel;
  g_atomic_int_set(&pipe->status, DT_DEV_PIXELPIPE_RUNNING);
  const gboolean stopped = dt_dev_pixelpipe_process(pipe, &dev, 0, 0, 8, 8, 1.f, DT_DEVICE_NONE);
  dt_atomic_set_int(&pipe->shutdown, DT_DEV_PIXELPIPE_STOP_NO);
  assert_int_equal(stopped, cancel);
  assert_int_equal(dt_pipe_status(pipe), cancel ? DT_DEV_PIXELPIPE_DIRTY : DT_DEV_PIXELPIPE_VALID);
}

static void _superseded(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  _attempt(pipe, .25f, FALSE);
  assert_non_null(pipe->frame);
  const uint32_t frame = dt_frame_id(pipe->frame);
  assert_null(exposure->histogram);
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_non_null(exposure->histogram);
  assert_int_equal(exposure->histogram_stats.pixels, 64);
  uint32_t bins[4 * 256];
  memcpy(bins, exposure->histogram, sizeof(bins));

  _attempt(pipe, .75f, TRUE);
  assert_int_equal(dt_frame_id(pipe->frame), frame);
  assert_false(pipe->plan_complete);
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_memory_equal(bins, exposure->histogram, sizeof(bins));
  _attempt(pipe, .75f, FALSE);
  assert_int_not_equal(dt_frame_id(pipe->frame), frame);
  assert_memory_equal(bins, exposure->histogram, sizeof(bins));
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_memory_not_equal(bins, exposure->histogram, sizeof(bins));
}

static void _arm_picker(void)
{
  sample.point[0] = .5f;
  dev.gui_module = picker.module = exposure;
  picker.picker_cst = IOP_CS_RGB;
  lib.proxy.colorpicker.primary_sample = &sample;
  lib.proxy.colorpicker.picker_proxy = &picker;
  exposure->request_color_pick = DT_REQUEST_COLORPICK_MODULE;
  exposure->picked_color[0] = -1.f;
}

static void _picker(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  _arm_picker();
  _attempt(pipe, .25f, TRUE);
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_float_equal(exposure->picked_color[0], -1.f, 0.f);

  _attempt(pipe, .25f, FALSE);
  sample.point[0] = .75f;
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_float_equal(exposure->picked_color[0], -1.f, 0.f);

  _attempt(pipe, .5f, FALSE);
  assert_float_equal(exposure->picked_color[0], -1.f, 0.f);
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_float_equal(exposure->picked_color[0], .5f, 1e-6f);
  assert_float_equal(exposure->picked_output_color[0], .5f, 1e-6f);
}

static void _requests(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  _arm_picker();
  _attempt(pipe, .5f, FALSE);
  dt_dev_invalidate(&dev);
  assert_int_equal(dt_pipe_status(pipe), DT_DEV_PIXELPIPE_VALID);
  assert_int_equal(dt_pipe_status(dev.full.pipe), DT_DEV_PIXELPIPE_DIRTY);

  // a delayed GTK callback must not consume superseded data
  dt_dev_invalidate_preview(&dev);
  dt_dev_pixelpipe_apply_observations(&dev);
  assert_float_equal(exposure->picked_color[0], -1.f, 0.f);
  assert_false(dt_pipe_accept(pipe));
  assert_int_equal(dt_pipe_status(pipe), DT_DEV_PIXELPIPE_DIRTY);
}

int main(int argc, char *argv[])
{
  const struct CMUnitTest tests[] = {
    cmocka_unit_test(_superseded),
    cmocka_unit_test(_picker),
    cmocka_unit_test(_requests)
  };
  return cmocka_run_group_tests(tests, _setup, _teardown);
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
