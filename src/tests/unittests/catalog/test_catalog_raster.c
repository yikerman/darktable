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
#include "common/pfm.h"
#include "develop/blend.h"
#include "develop/frame.h"
#include "develop/masks.h"
#include "develop/pixelpipe.h"
#include "halide/kernels.h"

#ifdef _WIN32
#include "win/main_wrapper.h"
#endif

static dt_develop_t dev;
static dt_develop_t *saved;
static dt_iop_module_t *source, *second, *crop, *exposure;
static float input[16 * 8 * 4] DT_ALIGNED_ARRAY;

static dt_iop_module_t *_add(const char *op)
{
  dt_iop_module_t *const m = calloc(1, sizeof(*m));
  assert_false(dt_iop_load_module_by_so(m, dt_iop_get_module_so(op), &dev));
  m->enabled = TRUE;
  m->iop_order = 100 * (1 + g_list_length(dev.iop));
  dev.iop = g_list_append(dev.iop, m);
  return m;
}

static void _mask_file(dt_iop_module_t *module, const char *name, const float left, const float right)
{
  float mask[16 * 8];
  for(int k = 0; k < 16 * 8; k++) mask[k] = k % 16 < 8 ? left : right;
  char *file = g_build_filename(darktable.configdir, name, NULL);
  dt_write_pfm(file, 16, 8, mask, sizeof(float));
  g_free(file);
  g_strlcpy(module->get_p(module->default_params, "path"), darktable.configdir, 2048);
  g_strlcpy(module->get_p(module->default_params, "file"), name, 2048);
}

static void _init_pipe(dt_dev_pixelpipe_t *pipe)
{
  dt_dev_pixelpipe_set_input(pipe, &dev, input, 16, 8, 1.f);
  dt_test_catalog_create_nodes(pipe, &dev);
  dt_ioppr_set_pipe_work_profile_info(&dev, pipe, DT_COLORSPACE_LIN_REC2020, "", INTENT_RELATIVE_COLORIMETRIC);
  // the fixture has no colorin, so scene RGB blending uses the input profile
  pipe->input_profile_info = pipe->work_profile_info;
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
  source = _add("rasterfile");
  second = _add("rasterfile");
  second->multi_priority = 1;
  crop = _add("crop");
  exposure = _add("exposure");
  _mask_file(source, "mask.pfm", .25f, .75f);
  _mask_file(second, "other.pfm", .5f, .5f);
  for(int k = 0; k < 16 * 8 * 4; k++) input[k] = .125f;

  dt_dev_pixelpipe_t *const pipe = dev.full.pipe;
  dt_dev_pixelpipe_cache_cleanup(pipe);
  assert_true(dt_dev_pixelpipe_cache_init(pipe, DT_PIPECACHE_MIN + 1));
  _init_pipe(pipe);
  *state = pipe;
  return 0;
}

static int _teardown(void **state)
{
  dt_dev_cleanup(&dev);
  darktable.develop = saved;
  return 0;
}

static void _commit(dt_dev_pixelpipe_t *pipe, const float offset, const float ev,
                    const int instance, const dt_mask_id_t group)
{
  dt_dev_pixelpipe_change(pipe, &dev);
  *(float *)crop->get_p(crop->default_params, "cx") = offset;
  *(float *)crop->get_p(crop->default_params, "cw") = offset + .5f;
  *(float *)crop->get_p(crop->default_params, "ch") = 1.f;
  *(float *)exposure->get_p(exposure->default_params, "exposure") = ev;
  dt_develop_blend_params_t blend;
  dt_develop_blend_init_blend_parameters(&blend, DEVELOP_BLEND_CS_RGB_SCENE);
  blend.mask_mode = DEVELOP_MASK_ENABLED | DEVELOP_MASK_RASTER;
  blend.raster_mask_id = BLEND_RASTER_ID;
  blend.raster_mask_instance = instance;
  g_strlcpy(blend.raster_mask_source, source->op, sizeof(blend.raster_mask_source));
  if(group)
  {
    blend.mask_mode = DEVELOP_MASK_ENABLED | DEVELOP_MASK_FLEXI;
    blend.mask_id = group;
  }
  for(GList *n = pipe->nodes; n; n = n->next)
  {
    dt_dev_pixelpipe_iop_t *const piece = n->data;
    dt_iop_module_t *const m = piece->module;
    dt_iop_commit_params(m, m->default_params, m == exposure ? &blend : m->default_blendop_params,
                         pipe, piece);
  }
  dt_dev_pixelpipe_get_dimensions(pipe, &dev, 16, 8, &pipe->processed_width, &pipe->processed_height);
  assert_int_equal(pipe->processed_width, 8);
  assert_int_equal(pipe->processed_height, 8);
}

static gpointer _process(gpointer data)
{
  dt_dev_pixelpipe_t *const pipe = data;
  g_atomic_int_set(&pipe->status, DT_DEV_PIXELPIPE_RUNNING);
  const gboolean failed = dt_dev_pixelpipe_process(pipe, &dev, 0, 0, 8, 8, 1.f);
  dt_atomic_set_int(&pipe->shutdown, DT_DEV_PIXELPIPE_STOP_NO);
  return GINT_TO_POINTER(failed);
}

static void _check(dt_dev_pixelpipe_t *pipe, const int instance, const float coverage, const float gain)
{
  dt_dev_pixelpipe_iop_t *const sink = g_list_last(pipe->nodes)->data;
  const dt_dev_pixelpipe_iop_t *const src = dt_dev_pixelpipe_raster_source(sink, source->op, instance);
  assert_ptr_equal(pipe->halide, darktable.compute_backend);
  dt_halide_buffer_t *const plane = dt_dev_get_raster_mask(src, BLEND_RASTER_ID, sink);
  assert_non_null(plane);
  if(dt_halide_on_device(pipe->halide))
  {
    const dt_halide_buffer_t *const original = g_hash_table_lookup(src->raster_masks, GINT_TO_POINTER(BLEND_RASTER_ID));
    assert_non_null(original);
    assert_null(original->buffer.host);
    assert_null(plane->buffer.host);
  }
  const float *const mask = dt_halide_host(plane);
  assert_non_null(mask);
  const float *const pixels = dt_frame_pixels(pipe->frame);
  for(int k = 0; k < 64; k++)
  {
    assert_float_equal(mask[k], coverage, 1e-6f);
    assert_float_equal(pixels[4*k], .125f * (1.f + (gain - 1.f) * coverage), 1e-6f);
  }
  dt_halide_free(plane);
}

static void _sequence(dt_dev_pixelpipe_t *pipe, const dt_mask_id_t group)
{
  // the second rasterfile requests the full image and extracts the crop.
  // Its input stays fixed while its output alternates between two origins
  _commit(pipe, 0.f, 1.f, 0, group);
  assert_null(_process(pipe));
  _check(pipe, 0, .25f, 2.f);
  _commit(pipe, .5f, 1.f, 0, group);
  assert_null(_process(pipe));
  _check(pipe, 0, .75f, 2.f);

  _commit(pipe, 0.f, 2.f, 0, group);
  assert_null(_process(pipe));
  _check(pipe, 0, .25f, 4.f);
  const uint64_t hits = pipe->cache.hits;
  assert_null(_process(pipe));
  assert_true(pipe->cache.hits > hits);
  assert_int_equal(((dt_dev_pixelpipe_iop_t *)pipe->nodes->next->data)->processed_roi_out.x, 0);
  _check(pipe, 0, .25f, 4.f);
  float warm[8 * 8 * 4];
  memcpy(warm, dt_frame_pixels(pipe->frame), sizeof(warm));

  dt_dev_pixelpipe_cache_flush(pipe);
  dt_dev_pixelpipe_cleanup_nodes(pipe);
  assert_int_equal(pipe->mask_cache_size, 0);
  dt_test_catalog_create_nodes(pipe, &dev);
  _commit(pipe, 0.f, 2.f, 0, group);
  assert_null(_process(pipe));
  assert_memory_equal(warm, dt_frame_pixels(pipe->frame), sizeof(warm));
}

static void _isolated_commit(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  exposure->blend_params->opacity = 37.f;
  const dt_develop_blend_params_t gui = *exposure->blend_params;
  _commit(pipe, 0.f, 1.f, 0, NO_MASKID);
  const dt_dev_pixelpipe_iop_t *const sink = g_list_last(pipe->nodes)->data;
  const dt_develop_blend_params_t *const committed = sink->blendop_data;
  assert_float_equal(committed->opacity, 100.f, 0.f);
  assert_float_equal(exposure->blend_params->opacity, 37.f, 0.f);
  assert_memory_equal(exposure->blend_params, &gui, sizeof(gui));
}

static void _classic(void **state)
{
  _sequence(*state, NO_MASKID);
}

static void _flexi(void **state)
{
  dt_masks_form_t *const raster = dt_masks_create(DT_MASKS_RASTER);
  dt_masks_point_raster_t *const ref = calloc(1, sizeof(*ref));
  g_strlcpy(ref->source, source->op, sizeof(ref->source));
  ref->id = BLEND_RASTER_ID;
  raster->points = g_list_append(NULL, ref);
  dt_masks_form_t *const group = dt_masks_create(DT_MASKS_GROUP);
  dev.forms = g_list_append(dev.forms, raster);
  dev.forms = g_list_append(dev.forms, group);
  group->points = g_list_append(NULL, dt_masks_marker_new(dev.forms, group, 0));
  dt_masks_point_group_t *const link = dt_masks_group_add_form(group, raster);
  link->opacity = 1.f;
  dt_dev_pixelpipe_t *const pipe = *state;
  _sequence(pipe, group->formid);

  // another instance can edit the link without recommitting this module
  _commit(pipe, .5f, 1.f, 0, group->formid);
  assert_null(_process(pipe));
  const dt_dev_pixelpipe_iop_t *const sink = g_list_last(pipe->nodes)->data;
  const dt_hash_t original = sink->plan.output;
  assert_null(sink->drawn);
  const dt_hash_t operation = sink->plan.operation;
  assert_float_equal(dt_frame_pixels(pipe->frame)[0], .21875f, 1e-6f);
  link->opacity = .25f;
  // rendering the bound document still sees the old shape
  assert_null(_process(pipe));
  assert_float_equal(dt_frame_pixels(pipe->frame)[0], .21875f, 1e-6f);
  dt_dev_pixelpipe_change(pipe, &dev);
  assert_null(_process(pipe));
  const dt_hash_t edited = sink->plan.output;
  assert_int_not_equal(edited, original);
  assert_int_equal(sink->plan.operation, operation);
  assert_float_equal(dt_frame_pixels(pipe->frame)[0], .1484375f, 1e-6f);
  _commit(pipe, .5f, 1.f, 0, group->formid);
  assert_null(_process(pipe));
  assert_int_equal(sink->plan.output, edited);
  link->opacity = 1.f;
  dt_dev_pixelpipe_change(pipe, &dev);
  assert_null(_process(pipe));
  assert_int_equal(sink->plan.output, original);
  assert_float_equal(dt_frame_pixels(pipe->frame)[0], .21875f, 1e-6f);
}

static dt_masks_form_t *_circle(const float radius)
{
  dt_masks_form_t *const circle = dt_masks_create(DT_MASKS_CIRCLE);
  dt_masks_point_circle_t *const point = calloc(1, sizeof(*point));
  *point = (dt_masks_point_circle_t){ .center = { .25f, .5f }, .radius = radius, .border = .05f };
  circle->points = g_list_append(NULL, point);
  dev.forms = g_list_append(dev.forms, circle);
  return circle;
}

static dt_masks_form_t *_group(const dt_masks_state_t op)
{
  dt_masks_form_t *const group = dt_masks_create(DT_MASKS_GROUP);
  dev.forms = g_list_append(dev.forms, group);
  group->points = g_list_append(NULL, dt_masks_marker_new(dev.forms, group, op));
  return group;
}

static dt_halide_buffer_t *_drawn(const dt_dev_pixelpipe_iop_t *piece, const dt_masks_form_t *form)
{
  const dt_dev_drawn_t *const d = g_hash_table_lookup(piece->drawn, GINT_TO_POINTER(form->formid));
  assert_non_null(d);
  assert_non_null(d->value->plane);
  return d->value->plane;
}

static void _drawn_crop(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  dt_masks_form_t *const circle = _circle(.25f);
  dt_masks_point_circle_t *const point = circle->points->data;
  dt_masks_form_t *const group = _group(0);
  dt_masks_group_add_form(group, circle)->opacity = 1.f;

  // the circle covers the center of the left crop and lies outside the right crop
  const int center = 4 * (4 * 8 + 4);
  _commit(pipe, 0.f, 1.f, 0, group->formid);
  assert_null(_process(pipe));
  assert_float_equal(dt_frame_pixels(pipe->frame)[center], .25f, 1e-6f);
  const dt_dev_pixelpipe_iop_t *const sink = g_list_last(pipe->nodes)->data;
  assert_int_equal(g_hash_table_size(sink->drawn), 1);
  dt_halide_buffer_t *const original = dt_halide_ref(_drawn(sink, group));
  _commit(pipe, 0.f, 2.f, 0, group->formid);
  assert_null(_process(pipe));
  assert_ptr_equal(_drawn(sink, group), original);
  assert_float_equal(dt_frame_pixels(pipe->frame)[center], .5f, 1e-6f);

  point->center[0] = .75f;
  _commit(pipe, 0.f, 1.f, 0, group->formid);
  assert_null(_process(pipe));
  assert_ptr_not_equal(_drawn(sink, group), original);
  assert_float_equal(dt_frame_pixels(pipe->frame)[center], .125f, 1e-6f);
  dt_halide_free(original);
  point->center[0] = .25f;
  _commit(pipe, 0.f, 1.f, 0, group->formid);
  assert_null(_process(pipe));
  assert_float_equal(dt_frame_pixels(pipe->frame)[center], .25f, 1e-6f);
  _commit(pipe, .5f, 1.f, 0, group->formid);
  assert_null(_process(pipe));
  const float warm = dt_frame_pixels(pipe->frame)[center];

  pipe->changed |= DT_DEV_PIPE_REMOVE;
  _commit(pipe, .5f, 1.f, 0, group->formid);
  assert_null(_process(pipe));
  assert_float_equal(dt_frame_pixels(pipe->frame)[center], .125f, 1e-6f);
  assert_float_equal(warm, dt_frame_pixels(pipe->frame)[center], 1e-6f);

  // an off-window drawing contributes zero. It still participates in inversion
  point->center[0] = .95f;
  _commit(pipe, 0.f, 1.f, 0, group->formid);
  assert_null(_process(pipe));
  assert_float_equal(dt_frame_pixels(pipe->frame)[center], .125f, 1e-6f);
  assert_ptr_equal(pipe->halide, darktable.compute_backend);
  if(dt_halide_on_device(pipe->halide))
    assert_null(_drawn(g_list_last(pipe->nodes)->data, group)->buffer.host);
  dt_masks_group_marker(group)->state |= DT_MASKS_STATE_OP_INVERT;
  _commit(pipe, 0.f, 1.f, 0, group->formid);
  assert_null(_process(pipe));
  assert_float_equal(dt_frame_pixels(pipe->frame)[center], .25f, 1e-6f);
}

static void _mixed_drawings(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  dt_masks_form_t *const group = _group(DT_MASKS_STATE_FLEXI_EXCLUSION);
  dt_masks_group_add_form(group, _circle(.25f))->opacity = .8f;
  dt_masks_group_add_form(group, _circle(.25f))->opacity = .2f;
  dt_masks_form_t *const guide = _circle(1.f);
  dt_masks_point_group_t *const refined = dt_masks_group_add_form(group, guide);
  refined->opacity = .25f;
  refined->refinement = (dt_masks_refinement_t){
    .enabled = DT_MASKS_REFINE_ELEMENT, .feathering_radius = 1.f,
    .feathering_guide = DEVELOP_MASK_GUIDE_OUT_BEFORE_BLUR
  };
  dt_masks_form_t *const shape = _circle(.25f);
  dt_masks_group_add_form(group, shape)->opacity = .5f;
  dt_masks_form_t *const nested = _group(0);
  dt_masks_group_add_form(nested, _circle(.25f))->opacity = .75f;
  dt_masks_group_add_form(nested, _circle(.25f))->opacity = .5f;
  dt_masks_group_add_form(group, nested)->opacity = 1.f;

  // ordered exclusion at the center gives .8 -> .64 -> .48 -> .26 -> .555
  const int center = 4 * (4 * 8 + 4);
  _commit(pipe, 0.f, 1.f, 0, group->formid);
  assert_null(_process(pipe));
  assert_float_equal(dt_frame_pixels(pipe->frame)[center], .125f * 1.555f, 1e-6f);
  const dt_dev_pixelpipe_iop_t *const sink = g_list_last(pipe->nodes)->data;
  const dt_masks_form_t *const forms[] = { group, guide, shape, nested };
  dt_halide_buffer_t *planes[G_N_ELEMENTS(forms)];
  assert_int_equal(g_hash_table_size(sink->drawn), G_N_ELEMENTS(forms));
  assert_int_equal(pipe->mask_cache_size, G_N_ELEMENTS(forms) * 8 * 8 * sizeof(float));
  for(size_t i = 0; i < G_N_ELEMENTS(forms); i++)
  {
    planes[i] = dt_halide_ref(_drawn(sink, forms[i]));
    if(dt_halide_on_device(pipe->halide)) assert_true(planes[i]->buffer.device);
  }

  _commit(pipe, 0.f, 2.f, 0, group->formid);
  assert_null(_process(pipe));
  assert_float_equal(dt_frame_pixels(pipe->frame)[center], .125f * (1.f + 3.f * .555f), 1e-6f);
  for(size_t i = 0; i < G_N_ELEMENTS(forms); i++)
    assert_ptr_equal(_drawn(sink, forms[i]), planes[i]);

  // an active group at zero opacity contributes zero, even when inverted
  dt_masks_group_marker(nested)->state |= DT_MASKS_STATE_OP_INVERT;
  dt_masks_group_marker(nested)->group_opacity = 0.f;
  _commit(pipe, 0.f, 1.f, 0, group->formid);
  assert_null(_process(pipe));
  assert_float_equal(dt_frame_pixels(pipe->frame)[center], .125f * 1.26f, 1e-6f);
  assert_ptr_not_equal(_drawn(sink, nested), planes[3]);
  for(size_t i = 0; i < 3; i++) assert_ptr_equal(_drawn(sink, forms[i]), planes[i]);
  for(size_t i = 0; i < G_N_ELEMENTS(forms); i++) dt_halide_free(planes[i]);

  float warm[8 * 8 * 4];
  memcpy(warm, dt_frame_pixels(pipe->frame), sizeof(warm));
  dt_dev_pixelpipe_cache_flush(pipe);
  assert_null(sink->drawn);
  assert_int_equal(pipe->mask_cache_size, 0);
  assert_null(_process(pipe));
  assert_non_null(sink->drawn);
  assert_memory_equal(warm, dt_frame_pixels(pipe->frame), sizeof(warm));
}

static void _shared_drawing(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  dt_masks_form_t *const shape = _circle(.25f);
  dt_masks_form_t *const mixed = _group(DT_MASKS_STATE_FLEXI_EXCLUSION);
  dt_masks_group_add_form(mixed, shape)->opacity = 1.f;
  dt_masks_point_group_t *const guided = dt_masks_group_add_form(mixed, _circle(1.f));
  guided->opacity = .25f;
  guided->refinement = (dt_masks_refinement_t){
    .enabled = DT_MASKS_REFINE_ELEMENT, .feathering_radius = 1.f,
    .feathering_guide = DEVELOP_MASK_GUIDE_OUT_BEFORE_BLUR
  };
  dt_masks_form_t *const plain = _group(0);
  dt_masks_group_add_form(plain, shape)->opacity = 1.f;
  dt_masks_form_t *const both = _group(DT_MASKS_STATE_FLEXI_EXCLUSION);
  dt_masks_group_add_form(both, mixed)->opacity = 1.f;
  dt_masks_group_add_form(both, plain)->opacity = 1.f;

  // one drawing is both the initial value of a mixed group and a complete mask
  const int center = 4 * (4 * 8 + 4);
  _commit(pipe, 0.f, 1.f, 0, both->formid);
  assert_null(_process(pipe));
  const dt_dev_pixelpipe_iop_t *const sink = g_list_last(pipe->nodes)->data;
  assert_float_equal(dt_frame_pixels(pipe->frame)[center], .125f * 1.25f, 1e-6f);
  assert_ptr_equal(_drawn(sink, mixed), _drawn(sink, plain));
  assert_int_equal(pipe->mask_cache_size, 2 * 8 * 8 * sizeof(float));

  // the circle samples every fourth pixel at native scale
  dt_halide_buffer_t *const whole = dt_halide_ref(_drawn(sink, mixed));
  const float expected = dt_frame_pixels(pipe->frame)[center];
  for(int x = 4; x > 0; x -= 2)
  {
    g_atomic_int_set(&pipe->status, DT_DEV_PIXELPIPE_RUNNING);
    assert_false(dt_dev_pixelpipe_process(pipe, &dev, x, 0, 4, 8, 1.f));
    dt_atomic_set_int(&pipe->shutdown, DT_DEV_PIXELPIPE_STOP_NO);
    assert_ptr_equal(pipe->halide, darktable.compute_backend);
    if(x == 4)
    {
      assert_ptr_equal(_drawn(sink, mixed), whole);
      assert_float_equal(dt_frame_pixels(pipe->frame)[4 * 4 * 4], expected, 1e-6f);
    }
    else
      assert_ptr_not_equal(_drawn(sink, mixed), whole);
  }
  dt_halide_free(whole);

  dt_masks_group_marker(plain)->group_opacity = .5f;
  _commit(pipe, 0.f, 1.f, 0, both->formid);
  assert_null(_process(pipe));
  // exclusion of .75 and .5 gives max(.25 * .5, .75 * .5)
  assert_float_equal(dt_frame_pixels(pipe->frame)[center], .125f * 1.375f, 1e-6f);
  assert_ptr_not_equal(_drawn(sink, mixed), _drawn(sink, plain));
}

static void _pan(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  _commit(pipe, .25f, 1.f, 0, NO_MASKID);
  dt_dev_pixelpipe_iop_t *const sink = g_list_last(pipe->nodes)->data;
  for(int i = 0; i < 3; i++)
  {
    const int x = i == 1 ? 4 : 0;
    g_atomic_int_set(&pipe->status, DT_DEV_PIXELPIPE_RUNNING);
    assert_false(dt_dev_pixelpipe_process(pipe, &dev, x, 0, 4, 8, 1.f));
    dt_atomic_set_int(&pipe->shutdown, DT_DEV_PIXELPIPE_STOP_NO);
    dt_halide_buffer_t *const plane = dt_dev_get_raster_mask(pipe->nodes->data, BLEND_RASTER_ID, sink);
    assert_non_null(plane);
    const float *const mask = dt_halide_host(plane);
    assert_non_null(mask);
    const float expected = x ? .75f : .25f;
    for(int k = 0; k < 32; k++)
    {
      assert_float_equal(mask[k], expected, 1e-6f);
      assert_float_equal(dt_frame_pixels(pipe->frame)[4*k], .125f * (1.f + expected), 1e-6f);
    }
    dt_halide_free(plane);
  }
}

static int _interrupt(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  const int err = piece->module->process_halide(piece, call);
  dt_pipe_request(piece->pipe);
  return err;
}

static void _cancel(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  _commit(pipe, 0.f, 1.f, 0, NO_MASKID);
  assert_null(_process(pipe));
  _commit(pipe, .5f, 3.f, 0, NO_MASKID);
  dt_dev_pixelpipe_iop_t *const src = pipe->nodes->data;
  const uint32_t frame = dt_frame_id(pipe->frame);
  dt_dev_pixelpipe_iop_t *const sink = g_list_last(pipe->nodes)->data;
  sink->process_halide = _interrupt;
  gpointer failed = _process(pipe);
  sink->process_halide = exposure->process_halide;
  assert_non_null(failed);
  assert_int_equal(dt_frame_id(pipe->frame), frame);
  assert_int_equal(src->raster_bytes, 0);
  assert_int_equal(g_hash_table_size(src->raster_masks), 0);
  assert_null(_process(pipe));
  _check(pipe, 0, .75f, 8.f);

  // a canceled downstream edit leaves an already accepted mask intact
  _commit(pipe, .5f, 2.f, 0, NO_MASKID);
  pipe->edit = sink;
  assert_null(_process(pipe));
  dt_halide_buffer_t *const plane = g_hash_table_lookup(src->raster_masks, GINT_TO_POINTER(BLEND_RASTER_ID));
  assert_non_null(plane);
  _commit(pipe, .5f, 1.f, 0, NO_MASKID);
  pipe->edit = sink;
  sink->process_halide = _interrupt;
  assert_non_null(_process(pipe));
  sink->process_halide = exposure->process_halide;
  assert_ptr_equal(g_hash_table_lookup(src->raster_masks, GINT_TO_POINTER(BLEND_RASTER_ID)), plane);
  assert_null(_process(pipe));
  _check(pipe, 0, .75f, 2.f);
}

static void _capture_view(dt_dev_pixelpipe_t *pipe)
{
  dev.gui_attached = TRUE;
  dt_dev_pixelpipe_capture_view(&dev, pipe);
  dev.gui_attached = FALSE;
  dt_dev_pixelpipe_change(pipe, &dev);
}

static void _mask_view(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  dev.gui_module = exposure;
  _capture_view(pipe);
  for(GList *it = pipe->nodes; it; it = it->next)
    ((dt_dev_pixelpipe_iop_t *)it->data)->enabled = TRUE;
  _commit(pipe, .5f, 1.f, 0, NO_MASKID);

  // the GUI can advance while the worker still owns the previous request
  exposure->suppress_mask = TRUE;
  assert_null(_process(pipe));
  _check(pipe, 0, .75f, 2.f);
  const dt_dev_pixelpipe_iop_t *const sink = g_list_last(pipe->nodes)->data;
  const dt_hash_t normal = pipe->backbuf_hash;
  const dt_hash_t operation = sink->plan.operation;
  const dt_hash_t input_key = sink->plan.input;

  _capture_view(pipe);
  exposure->suppress_mask = FALSE;
  assert_null(_process(pipe));
  assert_int_not_equal(pipe->backbuf_hash, normal);
  assert_int_equal(sink->plan.input, input_key);
  assert_int_equal(sink->plan.operation, operation);
  assert_float_equal(dt_frame_pixels(pipe->frame)[0], .25f, 1e-6f);

  exposure->request_mask_display = DT_DEV_PIXELPIPE_DISPLAY_MASK;
  _capture_view(pipe);
  exposure->request_mask_display = DT_DEV_PIXELPIPE_DISPLAY_NONE;
  assert_null(_process(pipe));
  assert_int_not_equal(pipe->backbuf_hash, normal);
  assert_int_equal(pipe->mask_display, DT_DEV_PIXELPIPE_DISPLAY_MASK);

  _capture_view(pipe);
  assert_null(_process(pipe));
  assert_int_equal(pipe->backbuf_hash, normal);
  assert_int_equal(pipe->mask_display, DT_DEV_PIXELPIPE_DISPLAY_NONE);
  _check(pipe, 0, .75f, 2.f);
  dev.gui_module = NULL;
  _capture_view(pipe);
  for(GList *it = pipe->nodes; it; it = it->next)
    ((dt_dev_pixelpipe_iop_t *)it->data)->enabled = TRUE;
}

static void _eviction(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  dt_dev_pixelpipe_iop_t *const src = pipe->nodes->data;
  _commit(pipe, .5f, 1.f, 0, NO_MASKID);
  assert_null(_process(pipe));
  assert_int_equal(src->raster_bytes, 16 * 8 * sizeof(float));
  assert_true(pipe->mask_cache_size >= src->raster_bytes);

  // the producer's plane can be missing even with a complete image
  dt_iop_piece_set_raster(src, BLEND_RASTER_ID, NULL);
  assert_int_equal(g_hash_table_size(src->raster_masks), 0);
  assert_true(dt_dev_pixelpipe_cache_available(pipe, pipe->backbuf_hash, 8 * 8 * 4 * sizeof(float)));
  assert_null(_process(pipe));
  assert_int_equal(src->raster_bytes, 16 * 8 * sizeof(float));
  const uint64_t hits = pipe->cache.hits;
  _check(pipe, 0, .75f, 2.f);
  assert_null(_process(pipe));
  assert_true(pipe->cache.hits > hits);
  _check(pipe, 0, .75f, 2.f);

  // releasing reusable storage leaves the published frame intact
  float frame[8 * 8 * 4];
  memcpy(frame, dt_frame_pixels(pipe->frame), sizeof(frame));
  dt_dev_pixelpipe_cache_flush(pipe);
  assert_int_equal(pipe->cache.allmem, 0);
  assert_memory_equal(frame, dt_frame_pixels(pipe->frame), sizeof(frame));
  assert_null(_process(pipe));
  _check(pipe, 0, .75f, 2.f);
}

// a producer can return valid pixels even when it cannot allocate its mask
static int _drop_mask(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  const int err = piece->module->process_halide(piece, call);
  dt_iop_piece_set_raster(piece, BLEND_RASTER_ID, NULL);
  return err;
}

static void _retry(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  _commit(pipe, 0.f, 1.f, 0, NO_MASKID);
  dt_dev_pixelpipe_cache_flush(pipe);
  dt_dev_pixelpipe_iop_t *const src = pipe->nodes->data;
  src->process_halide = _drop_mask;
  gpointer failed = _process(pipe);
  src->process_halide = source->process_halide;
  assert_null(failed);
  assert_float_equal(dt_frame_pixels(pipe->frame)[0], .125f, 1e-6f);
  assert_null(_process(pipe));
  _check(pipe, 0, .25f, 2.f);
  assert_null(_process(pipe));
  _check(pipe, 0, .25f, 2.f);
}

static void _instances(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  _commit(pipe, 0.f, 1.f, 1, NO_MASKID);
  assert_null(_process(pipe));
  _check(pipe, 1, .5f, 2.f);
  assert_int_equal(((dt_dev_pixelpipe_iop_t *)pipe->nodes->data)->raster_bytes, 0);
  _commit(pipe, 0.f, 1.f, 0, NO_MASKID);
  assert_null(_process(pipe));
  _check(pipe, 0, .25f, 2.f);

  char *file = g_build_filename(darktable.configdir, "mask.pfm", NULL);
  assert_int_equal(g_remove(file), 0);
  g_free(file);
  assert_null(_process(pipe));
  assert_float_equal(dt_frame_pixels(pipe->frame)[0], .125f, 1e-6f);
  _mask_file(source, "mask.pfm", .625f, .75f);
  assert_null(_process(pipe));
  _check(pipe, 0, .625f, 2.f);
  _mask_file(source, "mask.pfm", .25f, .75f);
}

static void _bound_order(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  _commit(pipe, .5f, 1.f, 0, NO_MASKID);
  const int order = crop->iop_order;
  // the editor retires the crop and renumbers the source while this
  // request still uses the previous operation order and mask reference
  crop->iop_order = INT_MAX;
  source->multi_priority = 2;
  dt_dev_pixelpipe_change(pipe, &dev);
  int width, height;
  dt_dev_pixelpipe_get_dimensions(pipe, &dev, 16, 8, &width, &height);
  gpointer failed = _process(pipe);
  crop->iop_order = order;
  source->multi_priority = 0;
  assert_null(failed);
  assert_int_equal(width, 8);
  assert_int_equal(height, 8);
  _check(pipe, 0, .75f, 2.f);
}

static void _two_pipes(void **state)
{
  dt_dev_pixelpipe_t *const a = *state;
  dt_dev_pixelpipe_t *const b = dev.preview2.pipe;
  _init_pipe(b);
  _commit(a, 0.f, 1.f, 0, NO_MASKID);
  _commit(b, .5f, 2.f, 0, NO_MASKID);
  GThread *const worker = g_thread_new("raster", _process, b);
  gpointer failed = _process(a);
  assert_null(g_thread_join(worker));
  assert_null(failed);
  _check(a, 0, .25f, 2.f);
  _check(b, 0, .75f, 4.f);
}

static void _uncached(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  dt_dev_pixelpipe_cache_cleanup(pipe);
  assert_true(dt_dev_pixelpipe_cache_init(pipe, DT_PIPECACHE_MIN));
  for(int i = 0; i < 3; i++)
  {
    const gboolean right = i == 1;
    _commit(pipe, right ? .5f : 0.f, 1.f, 0, NO_MASKID);
    assert_null(_process(pipe));
    const dt_dev_pixelpipe_iop_t *const producer = pipe->nodes->data;
    assert_ptr_equal(producer->plan.raster_sink, g_list_last(pipe->nodes)->data);
    const float *const pixels = dt_frame_pixels(pipe->frame);
    assert_float_equal(pixels[0], .125f * (right ? 1.75f : 1.25f), 1e-6f);
    assert_int_equal(pipe->mask_cache_size, 0);
  }
}

static void _export(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  pipe->store_all_raster_masks = TRUE;
  _commit(pipe, .5f, 1.f, 0, NO_MASKID);
  assert_null(_process(pipe));
  assert_true(g_slist_length(pipe->layers) >= 2);
  const dt_dev_layer_t *const first = pipe->layers->data;
  const dt_dev_layer_t *const second_layer = pipe->layers->next->data;
  const float *const a = first->pixels;
  const float *const b = second_layer->pixels;
  assert_non_null(a);
  assert_non_null(b);
  for(int k = 0; k < 64; k++)
  {
    assert_float_equal(a[k], .75f, 1e-6f);
    assert_float_equal(b[k], .5f, 1e-6f);
  }
}

static int layer_calls;

static int _fail_second_layer(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  if(dt_halide_on_device(call->backend) && ++layer_calls == 2)
    return halide_error_code_device_run_failed;
  return piece->module->process_halide(piece, call);
}

static void _layer_retry(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  pipe->store_all_raster_masks = TRUE;
  _commit(pipe, .5f, 1.f, 0, NO_MASKID);
  // without a blend consumer, only the encoder needs the two transformed layers
  dt_dev_pixelpipe_iop_t *const sink = g_list_last(pipe->nodes)->data;
  dt_iop_commit_params(exposure, exposure->default_params, exposure->default_blendop_params, pipe, sink);
  dt_dev_pixelpipe_iop_t *const mapping = dt_dev_distort_get_iop_pipe(&dev, pipe, crop);
  mapping->process_mask = _fail_second_layer;
  layer_calls = 0;
  assert_null(_process(pipe));
  mapping->process_mask = crop->process_halide;
  assert_int_equal(layer_calls, dt_halide_on_device(darktable.compute_backend) ? 2 : 0);
  assert_false(dt_halide_on_device(pipe->halide));
  assert_int_equal(g_slist_length(pipe->layers), 2);
  const dt_dev_layer_t *const a = pipe->layers->data;
  const dt_dev_layer_t *const b = pipe->layers->next->data;
  for(int i = 0; i < 64; i++)
  {
    assert_float_equal(a->pixels[i], .75f, 1e-6f);
    assert_float_equal(b->pixels[i], .5f, 1e-6f);
  }
}

static void _check_window_mask(dt_dev_pixelpipe_t *pipe)
{
  pipe->store_all_raster_masks = TRUE;
  _commit(pipe, .25f, 1.f, 0, NO_MASKID);
  // a filter margin cannot restrict the tonemapper's image-wide peak
  const dt_dev_render_request_t request = { .roi = { 3, 2, 4, 3, 1.f }, .filter_margin = 1 };
  g_atomic_int_set(&pipe->status, DT_DEV_PIXELPIPE_RUNNING);
  assert_false(dt_dev_pixelpipe_render(pipe, &dev, &request));
  dt_atomic_set_int(&pipe->shutdown, DT_DEV_PIXELPIPE_STOP_NO);
  const dt_dev_pixelpipe_iop_t *const last = g_list_last(pipe->nodes)->data;
  assert_int_equal(last->processed_roi_in.width, 8);
  assert_non_null(pipe->layers);
  const float *const mask = ((dt_dev_layer_t *)pipe->layers->data)->pixels;
  assert_non_null(mask);
  for(int i = 0; i < 12; i++)
    assert_float_equal(mask[i], (i % 4 == 0 ? .25f : .75f), 1e-6f);
}

static void _analysis_window(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  dt_dev_pixelpipe_cleanup_nodes(pipe);
  _add("globaltonemap");
  dt_test_catalog_create_nodes(pipe, &dev);
  _check_window_mask(pipe);
  dt_dev_pixelpipe_cache_cleanup(pipe);
  assert_true(dt_dev_pixelpipe_cache_init(pipe, DT_PIPECACHE_MIN + 1));
  pipe->store_all_raster_masks = FALSE;
  _commit(pipe, 0.f, 1.f, 0, NO_MASKID);
  dt_dev_pixelpipe_iop_t *const src = pipe->nodes->data;
  src->process_halide = _drop_mask;
  gpointer failed = _process(pipe);
  src->process_halide = source->process_halide;
  assert_null(failed);

  // Drago's peak must describe the recovered input on the very next frame
  assert_null(_process(pipe));
  const float recovered = dt_frame_pixels(pipe->frame)[0];
  dt_dev_pixelpipe_cache_flush(pipe);
  assert_null(_process(pipe));
  assert_float_equal(recovered, dt_frame_pixels(pipe->frame)[0], 1e-6f);
}

static float _render_detail(dt_dev_pixelpipe_t *pipe, dt_iop_module_t *raw,
                            const uint16_t white, const float ev)
{
  *(uint16_t *)raw->get_p(raw->params, "raw_white_point") = white;
  *(float *)exposure->get_p(exposure->params, "exposure") = ev;
  dt_dev_publish_edit(&dev, exposure);
  dt_dev_publish_edit(&dev, raw);
  dt_dev_pixelpipe_change(pipe, &dev);
  assert_null(_process(pipe));
  return dt_frame_pixels(pipe->frame)[0];
}

static void _detail_undo(void **state)
{
  dt_dev_pixelpipe_t *const pipe = *state;
  dt_dev_pixelpipe_cleanup_nodes(pipe);
  dt_dev_pixelpipe_cache_cleanup(pipe);
  assert_true(dt_dev_pixelpipe_cache_init(pipe, DT_PIPECACHE_MIN + 1));
  pipe->store_all_raster_masks = FALSE;
  for(GList *n = dev.iop; n; n = n->next)
    ((dt_iop_module_t *)n->data)->enabled = n->data == exposure;
  dev.image_storage.flags = DT_IMAGE_S_RAW;
  dev.image_storage.width = dev.image_storage.height = 8;
  dt_iop_module_t *const raw = _add("rawprepare");
  raw->iop_order = 10;
  raw->default_enabled = TRUE;
  dt_develop_blend_init_blend_parameters(exposure->blend_params, DEVELOP_BLEND_CS_RGB_SCENE);
  exposure->blend_params->mask_mode = DEVELOP_MASK_ENABLED;
  exposure->blend_params->details = .8f;
  // the ramp crosses the detail threshold when the raw white point changes
  for(int k = 0; k < 8 * 8; k++)
  {
    const float x = .2f + .018f * (k % 8);
    for_three_channels(c) input[4*k+c] = x * x;
  }
  dt_dev_pixelpipe_set_input(pipe, &dev, input, 8, 8, 1.f);
  dt_test_catalog_create_nodes(pipe, &dev);
  // start both edits with a populated detail plane on the same grid
  _render_detail(pipe, raw, 32768, 1.f);
  const float a = _render_detail(pipe, raw, UINT16_MAX, 1.f);
  const float b = _render_detail(pipe, raw, 16384, 1.f);
  assert_true(b > 4.f * a);

  // changing exposure after undo needs the detail plane matching the restored pixels
  const float warm = _render_detail(pipe, raw, UINT16_MAX, 2.f);
  dt_dev_pixelpipe_cache_flush(pipe);
  assert_null(_process(pipe));
  assert_float_equal(warm, dt_frame_pixels(pipe->frame)[0], 1e-6f);
}

int main(int argc, char *argv[])
{
  const int init = dt_test_catalog_init(argc > 1 ? argv[1] : NULL);
  if(init) return init;
  const struct CMUnitTest tests[] = {
    cmocka_unit_test(_isolated_commit),
    cmocka_unit_test(_classic),
    cmocka_unit_test(_flexi),
    cmocka_unit_test(_drawn_crop),
    cmocka_unit_test(_mixed_drawings),
    cmocka_unit_test(_shared_drawing),
    cmocka_unit_test(_pan),
    cmocka_unit_test(_cancel),
    cmocka_unit_test(_eviction),
    cmocka_unit_test(_retry),
    cmocka_unit_test(_instances),
    cmocka_unit_test(_bound_order),
    cmocka_unit_test(_two_pipes),
    cmocka_unit_test(_mask_view),
    cmocka_unit_test(_uncached),
    cmocka_unit_test(_export),
    cmocka_unit_test(_layer_retry),
    cmocka_unit_test(_analysis_window),
    cmocka_unit_test(_detail_undo)
  };
  const int result = cmocka_run_group_tests(tests, _setup, _teardown);
  dt_test_catalog_teardown(NULL);
  return result;
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
