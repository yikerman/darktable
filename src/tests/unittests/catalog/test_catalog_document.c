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
#include "common/database.h"
#include "common/debug.h"
#include "common/history.h"
#include "common/image_cache.h"
#include "common/interpolation.h"
#include "develop/blend.h"
#include "develop/masks.h"
#include "develop/pixelpipe.h"

#ifdef _WIN32
#include "win/main_wrapper.h"
#endif

static dt_develop_t dev;
static dt_develop_t *saved;
static dt_dev_pixelpipe_t pipe_data;
static dt_iop_module_t *exposure;

static void _init_pipe(dt_dev_pixelpipe_t *pipe)
{
  const int w = dev.image_storage.width, h = dev.image_storage.height;
  assert_true(dt_dev_pixelpipe_init_dummy(pipe, w, h));
  dt_dev_pixelpipe_set_input(pipe, &dev, NULL, w, h, 1.f);
}

static int _setup(void **state)
{
  saved = darktable.develop;
  dt_dev_init(&dev, FALSE);
  darktable.develop = &dev;
  dt_dev_load_image(&dev, dt_test_catalog_image("mire1.cr2"));
  exposure = dt_iop_get_module_by_op_priority(dev.iop, "exposure", 0);
  assert_non_null(exposure);
  _init_pipe(&pipe_data);
  return 0;
}

static int _teardown(void **state)
{
  dt_dev_pixelpipe_cleanup(&pipe_data);
  dt_dev_cleanup(&dev);
  darktable.develop = saved;
  return 0;
}

static void _set_exposure(dt_iop_module_t *module, const float ev, const float details)
{
  *(float *)module->get_p(module->params, "exposure") = ev;
  *(float *)module->get_p(module->params, "black") = 0.f;
  *(gboolean *)module->get_p(module->params, "compensate_exposure_bias") = FALSE;
  *(gboolean *)module->get_p(module->params, "compensate_hilite_pres") = FALSE;
  module->blend_params->mask_mode = DEVELOP_MASK_ENABLED;
  module->blend_params->details = details;
}

static void _edit(dt_iop_module_t *module, const float ev, const float details)
{
  _set_exposure(module, ev, details);
  dt_dev_add_history_item_ext(&dev, module, TRUE, TRUE);
}

static void _sync(void)
{
  dt_dev_pixelpipe_synch_all(&pipe_data, &dev);
  dt_dev_pixelpipe_plan(&pipe_data, &dev, NULL);
}

static void _publication(void **state)
{
  const int end = dev.history_end;
  dt_dev_pixelpipe_t other = { 0 };
  _init_pipe(&other);
  dt_dev_pixelpipe_change(&other, &dev);
  exposure->enabled = TRUE;
  _set_exposure(exposure, 1.f, 0.f);
  dt_dev_publish_edit(&dev, exposure);
  dt_dev_pixelpipe_change(&pipe_data, &dev);
  const dt_dev_pixelpipe_iop_t *const piece = dt_dev_distort_get_iop_pipe(&dev, &pipe_data, exposure);
  assert_float_equal(piece->linear.scale, 2.f, 1e-6f);

  // the editor can preview another value without recording an undo step
  _set_exposure(exposure, 2.f, 0.f);
  dt_dev_publish_edit(&dev, exposure);
  assert_int_equal(dev.history_end, end);
  assert_float_equal(piece->linear.scale, 2.f, 1e-6f);
  _set_exposure(exposure, 3.f, 0.f);
  dt_dev_pixelpipe_change(&pipe_data, &dev);
  assert_float_equal(piece->linear.scale, 4.f, 1e-6f);

  // a slower reader can skip the intermediate value
  dt_dev_pixelpipe_change(&other, &dev);
  const dt_dev_pixelpipe_iop_t *const late = dt_dev_distort_get_iop_pipe(&dev, &other, exposure);
  assert_float_equal(late->linear.scale, 4.f, 1e-6f);
  _sync();
  assert_float_equal(piece->linear.scale, late->linear.scale, 0.f);
  assert_int_equal(piece->hash, late->hash);
  dt_dev_pixelpipe_cleanup(&other);
}

static void _saved_history(void **state)
{
  dt_iop_module_t *const demosaic = dt_iop_get_module_by_op_priority(dev.iop, "demosaic", 0);
  demosaic->enabled = TRUE;
  *(gboolean *)demosaic->get_p(demosaic->params, "cs_enabled") = TRUE;
  *(float *)demosaic->get_p(demosaic->params, "cs_radius") = 0.f;
  dt_dev_publish_edit(&dev, demosaic);
  _sync();
  const dt_dev_pixelpipe_iop_t *const piece = dt_dev_distort_get_iop_pipe(&dev, &pipe_data, demosaic);
  const dt_hash_t operation = piece->plan.operation;
  assert_int_not_equal(operation, DT_INVALID_HASH);

  // another editor can save the same image while this document stays pinned
  const dt_imgid_t id = dev.image_storage.id;
  const gboolean altered = dt_image_altered(id);
  dt_history_hash_values_t original;
  dt_history_hash_read(id, &original);
  dt_history_hash_values_t other = { .basic = g_malloc0(1), .basic_len = 1,
                                     .current = g_malloc0(1), .current_len = 1 };
  other.current[0] = !altered;
  dt_history_hash_write(id, &other);
  assert_int_not_equal(dt_image_altered(id), altered);
  dt_dev_pixelpipe_synch_top(&pipe_data, &dev);
  dt_dev_pixelpipe_plan(&pipe_data, &dev, NULL);
  const dt_hash_t incremental = piece->plan.operation;
  _sync();
  dt_history_hash_write(id, &original);
  assert_int_equal(incremental, operation);
  assert_int_equal(piece->plan.operation, operation);
}

static void _defaults(void **state)
{
  dt_dev_pop_history_items_ext(&dev, 0);
  dt_iop_module_t *const colorout = dt_iop_get_module_by_op_priority(dev.iop, "colorout", 0);
  assert_true(colorout->default_enabled);
  dev.module_filter_out = g_list_append(NULL, "colorout");
  dt_dev_pixelpipe_create_nodes(&pipe_data, &dev);
  dt_dev_pixelpipe_change(&pipe_data, &dev);
  const dt_dev_pixelpipe_iop_t *const piece = dt_dev_distort_get_iop_pipe(&dev, &pipe_data, colorout);
  assert_false(piece->enabled);

  // recording an implicit default explicitly preserves the render request
  dt_dev_add_history_item_ext(&dev, colorout, FALSE, TRUE);
  _sync();
  assert_false(piece->enabled);
}

static void _details(void **state)
{
  dt_dev_pixelpipe_create_nodes(&pipe_data, &dev);
  _edit(exposure, 1.f, .5f);
  const int first = dev.history_end;
  dt_dev_history_seal(&dev, TRUE);
  _edit(exposure, 2.f, 0.f);
  assert_int_equal(dev.history_end, first + 1);
  _sync();
  assert_null(pipe_data.detail_sink);

  dt_dev_pop_history_items_ext(&dev, first);
  _sync();
  assert_ptr_equal(pipe_data.detail_sink, dt_dev_distort_get_iop_pipe(&dev, &pipe_data, exposure));
  dt_dev_pop_history_items_ext(&dev, first + 1);
  _sync();
  assert_null(pipe_data.detail_sink);
}

static void _restore_inputs(void **state)
{
  _edit(exposure, 1.f, 0.f);
  const int first = dev.history_end;
  dt_dev_history_seal(&dev, TRUE);
  _edit(exposure, 2.f, 0.f);
  dt_dev_pixelpipe_change(&pipe_data, &dev);
  dt_iop_module_t *const raw = dt_iop_get_module_by_op_priority(dev.iop, "rawprepare", 0);
  const dt_dev_pixelpipe_iop_t *const sensor = dt_dev_distort_get_iop_pipe(&dev, &pipe_data, raw);
  const dt_dev_pixelpipe_iop_t *const gain = dt_dev_distort_get_iop_pipe(&dev, &pipe_data, exposure);
  const uint64_t revision = sensor->edit_revision;

  for(int i = 0; i < 2; i++)
  {
    dt_dev_pop_history_items_ext(&dev, first + i);
    dt_dev_pixelpipe_change(&pipe_data, &dev);
    assert_ptr_equal(dt_dev_distort_get_iop_pipe(&dev, &pipe_data, raw), sensor);
    assert_int_equal(sensor->edit_revision, revision);
    assert_float_equal(gain->linear.scale, i ? 4.f : 2.f, 1e-6f);
  }
}

static void _restore_shapes(void **state)
{
  _edit(exposure, 1.f, 0.f);
  dt_dev_history_item_t *const row = g_list_last(dev.history)->data;
  dt_masks_form_t *const circle = dt_masks_create(DT_MASKS_CIRCLE);
  dt_masks_point_circle_t *const point = calloc(1, sizeof(*point));
  point->radius = .25f;
  circle->points = g_list_append(NULL, point);
  row->forms = g_list_append(NULL, circle);
  dt_masks_replace_current_forms(&dev, row->forms);
  GList *const live = dev.forms;

  // undo can replace the whole history at the same cursor position
  GList *const current = dev.history;
  dev.history = dt_history_duplicate(current);
  dt_dev_pop_history_items_ext(&dev, dev.history_end);
  assert_ptr_equal(dev.forms, live);
  dt_dev_history_item_t *const other = g_list_last(dev.history)->data;
  dt_masks_form_t *const changed = other->forms->data;
  ((dt_masks_point_circle_t *)changed->points->data)->radius = .5f;
  dt_dev_pop_history_items_ext(&dev, dev.history_end);
  const dt_masks_form_t *const restored = dev.forms->data;
  assert_float_equal(((dt_masks_point_circle_t *)restored->points->data)->radius, .5f, 0.f);
  assert_float_equal(point->radius, .25f, 0.f);
  g_list_free_full(current, dt_dev_free_history_item);
}

static void _update_top(void **state)
{
  dt_dev_pixelpipe_create_nodes(&pipe_data, &dev);
  _edit(exposure, 1.f, .5f);
  const int end = dev.history_end;
  _sync();
  assert_non_null(pipe_data.detail_sink);

  _edit(exposure, 2.f, 0.f);
  assert_int_equal(dev.history_end, end);
  dt_dev_pixelpipe_change(&pipe_data, &dev);
  dt_dev_pixelpipe_plan(&pipe_data, &dev, NULL);
  assert_null(pipe_data.detail_sink);
  const dt_dev_pixelpipe_iop_t *const piece = dt_dev_distort_get_iop_pipe(&dev, &pipe_data, exposure);
  assert_float_equal(piece->linear.scale, 4.f, 1e-6f);
}

static dt_iop_module_t *committed[2];
static size_t count;

static void _record(dt_iop_module_t *self, dt_iop_params_t *params,
                    dt_dev_pixelpipe_t *pipe, dt_dev_pixelpipe_iop_t *piece)
{
  if(count < G_N_ELEMENTS(committed)) committed[count] = self;
  count++;
  self->so->commit_params(self, params, pipe, piece);
}

static void _instances(void **state)
{
  dt_iop_module_t *const second = dt_dev_module_duplicate(&dev, exposure);
  assert_non_null(second);
  dt_iop_reload_defaults(second);
  dt_dev_pixelpipe_create_nodes(&pipe_data, &dev);
  _edit(exposure, 1.f, 0.f);
  _edit(second, 2.f, 0.f);
  _edit(exposure, 3.f, 0.f);

  // the editor can already be working on a subsequent change
  float *const slider = exposure->get_p(exposure->params, "exposure");
  *slider = 4.f;
  exposure->blend_params->opacity = 17.f;
  count = 0;
  exposure->commit_params = second->commit_params = _record;
  _sync();
  assert_int_equal(count, 2);
  assert_ptr_equal(committed[0], exposure);
  assert_ptr_equal(committed[1], second);
  const dt_dev_pixelpipe_iop_t *const a = dt_dev_distort_get_iop_pipe(&dev, &pipe_data, exposure);
  const dt_dev_pixelpipe_iop_t *const b = dt_dev_distort_get_iop_pipe(&dev, &pipe_data, second);
  assert_float_equal(a->linear.scale, 8.f, 1e-6f);
  assert_float_equal(b->linear.scale, 4.f, 1e-6f);
  const dt_develop_blend_params_t *const blend = a->blendop_data;
  assert_float_equal(blend->opacity, 100.f, 0.f);
  assert_float_equal(*slider, 4.f, 0.f);
  assert_float_equal(exposure->blend_params->opacity, 17.f, 0.f);

  // each pipe can miss any number of edits between two requests
  _edit(second, -1.f, 0.f);
  _edit(exposure, -2.f, 0.f);
  dt_dev_history_seal(&dev, TRUE);
  _edit(second, 1.f, 0.f);
  count = 0;
  dt_dev_pixelpipe_change(&pipe_data, &dev);
  assert_int_equal(count, 2);
  assert_ptr_equal(committed[0], exposure);
  assert_ptr_equal(committed[1], second);
  assert_float_equal(a->linear.scale, .25f, 1e-6f);
  assert_float_equal(b->linear.scale, 2.f, 1e-6f);
  const dt_hash_t a_key = a->hash;
  const dt_hash_t b_key = b->hash;
  _sync();
  assert_int_equal(a->hash, a_key);
  assert_int_equal(b->hash, b_key);
}

static void _remove_with_redo(void **state)
{
  dt_iop_module_t *const second = dt_dev_module_duplicate(&dev, exposure);
  assert_non_null(second);
  dt_iop_reload_defaults(second);
  _edit(second, 1.f, 0.f);
  _edit(exposure, 2.f, 0.f);
  const int end = dev.history_end;
  _edit(second, 3.f, 0.f);
  dt_dev_pop_history_items_ext(&dev, end);

  // only the first edit of the removed instance precedes the cursor
  dev.gui_attached = TRUE;
  dt_dev_module_remove(&dev, second);
  dev.gui_attached = FALSE;
  dev.alliop = g_list_append(dev.alliop, second);
  assert_int_equal(dev.history_end, end - 1);
  dt_dev_pixelpipe_create_nodes(&pipe_data, &dev);
  _sync();
  const dt_dev_pixelpipe_iop_t *const piece = dt_dev_distort_get_iop_pipe(&dev, &pipe_data, exposure);
  assert_float_equal(piece->linear.scale, 4.f, 1e-6f);
}

static void _lens_defaults(void **state)
{
  dt_iop_module_t *const lens = dt_iop_get_module_by_op_priority(dev.iop, "lens", 0);
  assert_non_null(lens);
  dt_dev_pixelpipe_create_nodes(&pipe_data, &dev);
  // a preset can override the correction method while keeping autodetection
  int *const method = lens->get_p(lens->default_params, "method");
  const int original = *method;
  *(int *)lens->get_p(lens->params, "method") = 2; // only manual vignette
  *(gboolean *)lens->get_p(lens->params, "has_been_set") = FALSE;
  dt_dev_add_history_item_ext(&dev, lens, TRUE, TRUE);
  _sync();
  assert_int_equal(*method, original);
}

static void _auto_init(void **state)
{
  _edit(exposure, 2.f, 0.f);
  const int index = dev.history_end - 1;
  const int size = exposure->params_size;
  dt_dev_history_seal(&dev, TRUE);
  GList *used = NULL;
  assert_true(dt_history_merge_module_into_history(&dev, NULL, exposure, &used, FALSE, TRUE));
  g_list_free(used);
  assert_int_equal(exposure->params_size, size);
  assert_memory_equal(exposure->params, exposure->default_params, size);
  dt_dev_write_history(&dev);

  // another catalog operation may load and save the stack before a
  // renderer has decoded the source and can resolve image defaults
  dt_develop_t copy;
  dt_dev_init(&copy, FALSE);
  copy.iop = dt_iop_load_modules_ext(&copy, TRUE);
  copy.image_storage.id = dev.image_storage.id;
  dt_dev_read_history_ext(&copy, copy.image_storage.id, TRUE);
  dt_dev_cleanup(&copy);

  // only the auto-init row serializes as an empty parameter blob
  sqlite3_stmt *stmt;
  DT_DEBUG_SQLITE3_PREPARE_V2(dt_database_get(darktable.db),
    "SELECT length(op_params) FROM main.history WHERE imgid = ?1 AND num >= ?2 ORDER BY num",
    -1, &stmt, NULL);
  DT_DEBUG_SQLITE3_BIND_INT(stmt, 1, dev.image_storage.id);
  DT_DEBUG_SQLITE3_BIND_INT(stmt, 2, index);
  assert_int_equal(sqlite3_step(stmt), SQLITE_ROW);
  assert_int_equal(sqlite3_column_int(stmt, 0), size);
  assert_int_equal(sqlite3_step(stmt), SQLITE_ROW);
  assert_int_equal(sqlite3_column_int(stmt, 0), 0);
  sqlite3_finalize(stmt);
  dt_dev_pop_history_items_ext(&dev, index + 1);
  dt_dev_pixelpipe_create_nodes(&pipe_data, &dev);
  _sync();
  assert_float_equal(dt_dev_distort_get_iop_pipe(&dev, &pipe_data, exposure)->linear.scale, 4.f, 1e-6f);
}

static void _topology(void **state)
{
  dt_dev_pixelpipe_create_nodes(&pipe_data, &dev);
  _sync();
  dt_iop_module_t *const second = dt_dev_module_duplicate(&dev, exposure);
  assert_non_null(second);
  dt_iop_reload_defaults(second);
  _edit(second, 2.f, 0.f);
  dt_dev_pixelpipe_change(&pipe_data, &dev);
  const dt_dev_pixelpipe_iop_t *const piece = dt_dev_distort_get_iop_pipe(&dev, &pipe_data, second);
  assert_non_null(piece);
  assert_float_equal(piece->linear.scale, 4.f, 1e-6f);
}

static int _catalog_width(void)
{
  const dt_image_t *const image = dt_image_cache_get(dev.image_storage.id, 'r');
  const int width = image->p_width;
  dt_image_cache_read_release(image);
  return width;
}

static void _sensor_crop(void **state)
{
  dt_iop_module_t *const raw = dt_iop_get_module_by_op_priority(dev.iop, "rawprepare", 0);
  const int width = _catalog_width();
  dt_dev_pixelpipe_create_nodes(&pipe_data, &dev);
  _sync();
  const int original = pipe_data.image.p_width;
  *(int *)raw->get_p(raw->params, "left") += 4;
  dt_dev_add_history_item_ext(&dev, raw, TRUE, TRUE);
  dt_dev_pixelpipe_change(&pipe_data, &dev);
  // a private export crop must never change the catalog or an earlier request
  assert_int_equal(_catalog_width(), width);
  assert_int_equal(pipe_data.image.p_width, original - 4);
  *(int *)raw->get_p(raw->params, "left") += 2;
  dt_dev_add_history_item_ext(&dev, raw, TRUE, TRUE);
  assert_int_equal(pipe_data.image.p_width, original - 4);
  _sync();
  assert_int_equal(pipe_data.image.p_width, original - 6);
}

static void _bound_image(void **state)
{
  dt_iop_module_t *const flip = dt_iop_get_module_by_op_priority(dev.iop, "flip", 0);
  dt_iop_module_t *const ca = dt_iop_get_module_by_op_priority(dev.iop, "cacorrect", 0);
  dt_dev_pixelpipe_create_nodes(&pipe_data, &dev);
  dt_dev_pixelpipe_iop_t *const rotation = dt_dev_distort_get_iop_pipe(&dev, &pipe_data, flip);
  dt_dev_pixelpipe_iop_t *const correction = dt_dev_distort_get_iop_pipe(&dev, &pipe_data, ca);

  // a later source change in the editor must not affect a bound image
  pipe_data.image.orientation = ORIENTATION_ROTATE_CCW_90_DEG;
  assert_true(dt_image_is_bayerRGB(&pipe_data.image));
  dev.image_storage.orientation = ORIENTATION_NONE;
  dev.image_storage.buf_dsc.filters = 9;
  *(dt_image_orientation_t *)flip->get_p(flip->params, "orientation") = ORIENTATION_NULL;
  rotation->enabled = correction->enabled = TRUE;
  dt_iop_commit_params(flip, flip->params, flip->blend_params, &pipe_data, rotation);
  dt_iop_commit_params(ca, ca->params, ca->blend_params, &pipe_data, correction);

  const dt_iop_roi_t in = { .width = 24, .height = 32, .scale = 1.f };
  dt_iop_roi_t out;
  flip->modify_roi_out(flip, rotation, &out, &in);
  assert_true(rotation->enabled);
  assert_int_equal(out.width, in.height);
  assert_int_equal(out.height, in.width);
  assert_true(correction->enabled);

  // both rotations have the same dimensions and the same autodetect parameter
  for(GList *n = pipe_data.nodes; n; n = n->next)
    ((dt_dev_pixelpipe_iop_t *)n->data)->enabled = n->data == rotation;
  dt_dev_pixelpipe_plan(&pipe_data, &dev, NULL);
  const dt_hash_t key = rotation->plan.output;
  pipe_data.image.orientation = ORIENTATION_ROTATE_CW_90_DEG;
  dt_iop_commit_params(flip, flip->params, flip->blend_params, &pipe_data, rotation);
  dt_dev_pixelpipe_plan(&pipe_data, &dev, NULL);
  assert_int_not_equal(rotation->plan.output, key);
}

static dt_hash_t _noise_key(dt_dev_pixelpipe_iop_t *piece)
{
  dt_iop_module_t *const module = piece->module;
  dt_iop_commit_params(module, module->params, module->blend_params, &pipe_data, piece);
  dt_dev_pixelpipe_plan(&pipe_data, &dev, NULL);
  return piece->plan.output;
}

static void _noise_inputs(void **state)
{
  dt_iop_module_t *const noise = dt_iop_get_module_by_op_priority(dev.iop, "denoiseprofile", 0);
  dt_dev_pixelpipe_create_nodes(&pipe_data, &dev);
  dt_dev_pixelpipe_iop_t *const piece = dt_dev_distort_get_iop_pipe(&dev, &pipe_data, noise);
  for(GList *n = pipe_data.nodes; n; n = n->next)
    ((dt_dev_pixelpipe_iop_t *)n->data)->enabled = n->data == piece;
  float *const a = noise->get_p(noise->params, "a");
  a[0] = -1.f;
  dt_image_t *const image = &pipe_data.image;
  image->camera_maker[0] = '\0'; // select the embedded profile
  image->has_dng_noise_profile = TRUE;
  image->dng_noise_a[1] = .0002f;
  image->dng_noise_b[1] = .0001f;
  const dt_hash_t key = _noise_key(piece);
  image->dng_noise_a[0] = .0004f;
  assert_int_equal(_noise_key(piece), key);
  image->dng_noise_a[1] = .0004f;
  assert_int_not_equal(_noise_key(piece), key);
  image->dng_noise_a[1] = .0002f;
  image->dng_noise_b[1] = .0003f;
  assert_int_not_equal(_noise_key(piece), key);
  a[0] = .0001f;
  const dt_hash_t manual = _noise_key(piece);
  image->dng_noise_b[1] = .0001f;
  assert_int_equal(_noise_key(piece), manual);
}

static void _legacy_acquire(void **state)
{
  dt_iop_module_t *const transfer = dt_iop_get_module_by_op_priority(dev.iop, "colortransfer", 0);
  pipe_data.type = DT_DEV_PIXELPIPE_PREVIEW;
  dt_dev_pixelpipe_create_nodes(&pipe_data, &dev);
  dt_dev_pixelpipe_iop_t *const piece = dt_dev_distort_get_iop_pipe(&dev, &pipe_data, transfer);
  piece->enabled = TRUE;
  int *const flag = transfer->get_p(transfer->params, "flag");
  *flag = 0; // a saved acquire request from the retired UI
  dt_iop_commit_params(transfer, transfer->params, transfer->blend_params, &pipe_data, piece);
  piece->dsc_in = piece->plan.format =
    (dt_iop_buffer_dsc_t){ .channels = 4, .datatype = TYPE_FLOAT, .cst = IOP_CS_LAB };
  const dt_iop_roi_t roi = { .width = 2, .height = 2, .scale = 1.f };
  const float in[16] DT_ALIGNED_ARRAY = { 19.f, 2.f, 3.f, 1.f };
  float out[16] DT_ALIGNED_ARRAY;
  transfer->process(transfer, piece, in, out, &roi, &roi);
  assert_false(piece->process_failed);
  assert_memory_equal(out, in, sizeof(in));
  assert_int_equal(*flag, 0);
}

static void _scaling_policy(void **state)
{
  dt_iop_module_t *const early = dt_iop_get_module_by_op_priority(dev.iop, "demosaicscale", 0);
  dt_iop_module_t *const late = dt_iop_get_module_by_op_priority(dev.iop, "finalscale", 0);
  pipe_data.type = DT_DEV_PIXELPIPE_FULL;
  dt_dev_pixelpipe_create_nodes(&pipe_data, &dev);
  dt_dev_pixelpipe_iop_t *const before = dt_dev_distort_get_iop_pipe(&dev, &pipe_data, early);
  dt_dev_pixelpipe_iop_t *const after = dt_dev_distort_get_iop_pipe(&dev, &pipe_data, late);
  after->buf_in = (dt_iop_roi_t){ .width = 80, .height = 60, .scale = 1.f };
  const dt_iop_roi_t out = { .x = 4, .y = 8, .width = 20, .height = 16, .scale = .5f };
  for(int hq = 0; hq <= 1; hq++)
  {
    pipe_data.view.late_scaling = hq;
    dev.late_scaling.enabled = !hq;
    before->enabled = TRUE;
    dt_iop_commit_params(early, early->params, early->blend_params, &pipe_data, before);
    dt_iop_commit_params(late, late->params, late->blend_params, &pipe_data, after);
    assert_int_equal(before->enabled, !hq);
    assert_int_equal(after->enabled, hq);
    dt_iop_roi_t in;
    late->modify_roi_in(late, after, &out, &in);
    assert_int_equal(in.width, hq ? 80 : 40);
    assert_int_equal(in.height, hq ? 60 : 32);
  }
}

static void _scaled_tile(void **state)
{
  dt_iop_module_t *const scale = dt_iop_get_module_by_op_priority(dev.iop, "finalscale", 0);
  pipe_data.type = DT_DEV_PIXELPIPE_EXPORT;
  pipe_data.image.buf_dsc = (dt_iop_buffer_dsc_t){ .channels = 4, .datatype = TYPE_FLOAT, .cst = IOP_CS_RGB };
  dt_dev_pixelpipe_create_nodes(&pipe_data, &dev);
  dt_dev_pixelpipe_iop_t *const piece = dt_dev_distort_get_iop_pipe(&dev, &pipe_data, scale);
  piece->buf_in = (dt_iop_roi_t){ .width = 48, .height = 128, .scale = 1.f };
  float input[48 * 128 * 4] DT_ALIGNED_ARRAY;
  float whole[16 * 48 * 4] DT_ALIGNED_ARRAY;
  float tile[16 * 24 * 4] DT_ALIGNED_ARRAY;
  float mask[48 * 128] DT_ALIGNED_ARRAY, sampled[16 * 48] DT_ALIGNED_ARRAY;
  for(size_t k = 0; k < G_N_ELEMENTS(input); k++) input[k] = (k * 37 % 503) / 503.f;
  for(size_t k = 0; k < G_N_ELEMENTS(mask); k++) mask[k] = input[4*k];

  for(GList *n = pipe_data.nodes; n; n = n->next)
    ((dt_dev_pixelpipe_iop_t *)n->data)->enabled = n->data == piece;
  const char *const pref = "plugins/lighttable/export/pixel_interpolator";
  g_autofree char *original = dt_conf_get_string(pref);
  const char *const modes[] = { "bilinear", "bicubic", "lanczos2", "lanczos3" };
  const float scales[] = { 1.f, .43f, 1.3f, .43f };
  dt_hash_t previous = DT_INVALID_HASH;
  for(size_t i = 0; i < G_N_ELEMENTS(modes); i++)
  {
    dt_conf_set_string(pref, modes[i]);
    pipe_data.scale_filter = dt_interpolation_new(DT_INTERPOLATION_USERPREF);
    dt_dev_pixelpipe_plan(&pipe_data, &dev, NULL);
    assert_int_not_equal(piece->plan.operation, previous);
    previous = piece->plan.operation;
    const dt_iop_roi_t out = { 7, 5, 16, 48, scales[i] };
    dt_iop_roi_t in;
    piece->processed_roi_out = out;
    scale->modify_roi_in(scale, piece, &out, &in);
    piece->processed_roi_in = in;
    scale->process(scale, piece, input, whole, &in, &out);
    assert_false(piece->process_failed);

    // both the mask and a later tile must keep the original filter and origin
    dt_conf_set_string(pref, modes[(i + 1) % G_N_ELEMENTS(modes)]);
    scale->distort_mask(scale, piece, mask, sampled, &in, &out);
    assert_false(piece->process_failed);
    for(size_t k = 0; k < G_N_ELEMENTS(sampled); k++)
      assert_float_equal(sampled[k], CLIP(whole[4*k]), 1e-5f);

    // the bottom half has all its filter support even without the first 13 input rows
    const dt_iop_roi_t rows = { in.x, in.y + 13, in.width, in.height - 13, in.scale };
    const dt_iop_roi_t bottom = { out.x, out.y + 24, out.width, 24, out.scale };
    pipe_data.tiling = TRUE;
    scale->process(scale, piece, input + 13 * in.width * 4, tile, &rows, &bottom);
    pipe_data.tiling = FALSE;
    assert_false(piece->process_failed);
    assert_memory_equal(tile, whole + 24 * out.width * 4, sizeof(tile));
  }
  dt_conf_set_string(pref, original);
}

static void _branch_from_defaults(void **state)
{
  dt_iop_module_t *const raw = dt_iop_get_module_by_op_priority(dev.iop, "rawprepare", 0);
  *(int *)raw->get_p(raw->params, "left") += 4;
  dt_dev_add_history_item_ext(&dev, raw, TRUE, TRUE);
  dt_dev_pop_history_items_ext(&dev, 0);
  const int width = dev.image_storage.p_width;
  _edit(exposure, 1.f, 0.f);
  dt_dev_pixelpipe_change(&pipe_data, &dev);
  assert_int_equal(pipe_data.image.p_width, width);
  // restoring the new branch must not resurrect the discarded sensor crop
  dt_dev_pop_history_items_ext(&dev, dev.history_end);
  assert_memory_equal(raw->params, raw->default_params, raw->params_size);
}

static void _headless(void **state)
{
  _edit(exposure, 2.f, 0.f);
  const int end = dev.history_end;
  dt_dev_history_seal(&dev, TRUE);
  exposure->enabled = FALSE;
  *(float *)exposure->get_p(exposure->params, "exposure") = 3.f;
  exposure->blend_params->details = .5f;
  dt_dev_add_history_item_ext(&dev, exposure, FALSE, TRUE);
  dt_dev_pop_history_items_ext(&dev, end);
  dt_dev_write_history(&dev);

  // export loads the saved cursor without a GUI history pop
  _teardown(state);
  _setup(state);
  dt_dev_pixelpipe_create_nodes(&pipe_data, &dev);
  _sync();
  const dt_dev_pixelpipe_iop_t *const piece = dt_dev_distort_get_iop_pipe(&dev, &pipe_data, exposure);
  assert_true(piece->enabled);
  assert_float_equal(piece->linear.scale, 4.f, 1e-6f);

  dt_dev_pop_history_items_ext(&dev, end + 1);
  _sync();
  assert_false(piece->enabled);
  assert_null(pipe_data.detail_sink);
  assert_float_equal(*(float *)exposure->get_p(exposure->params, "exposure"), 3.f, 0.f);
  assert_float_equal(exposure->blend_params->details, .5f, 0.f);

  dt_dev_pop_history_items_ext(&dev, 0);
  _sync();
  dt_iop_module_t *const raw = dt_iop_get_module_by_op_priority(dev.iop, "rawprepare", 0);
  assert_non_null(raw);
  assert_true(raw->default_enabled);
  assert_true(dt_dev_distort_get_iop_pipe(&dev, &pipe_data, raw)->enabled);
  assert_memory_equal(exposure->params, exposure->default_params, exposure->params_size);
}

int main(int argc, char *argv[])
{
  const struct CMUnitTest tests[] = {
    cmocka_unit_test_setup_teardown(_saved_history, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_publication, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_defaults, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_details, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_restore_inputs, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_restore_shapes, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_update_top, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_instances, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_remove_with_redo, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_lens_defaults, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_auto_init, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_topology, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_sensor_crop, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_bound_image, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_noise_inputs, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_legacy_acquire, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_scaling_policy, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_scaled_tile, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_branch_from_defaults, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_headless, _setup, _teardown)
  };
  return cmocka_run_group_tests(tests, dt_test_catalog_setup, dt_test_catalog_teardown);
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
