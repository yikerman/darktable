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

// A pipe may enable a different set of instances from the darkroom.
// The consumer and its reference must both belong to the planned chain.

#include "flexi_fixture.h"

#include "develop/pixelpipe_hb.h"

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <cmocka.h>

// ---------------------------------------------------------------------------
// the bench
// ---------------------------------------------------------------------------

#define SOURCE_OP "exposure"
#define SINK_OP   "colorbalancergb"
#define RASTER_ID 7

typedef struct
{
  dt_develop_t dev;

  dt_iop_module_so_t source_so, sink_so;
  dt_iop_module_t source, sink;
  dt_dev_pixelpipe_t pipe;
  dt_dev_pixelpipe_iop_t source_piece, sink_piece;
  dt_develop_blend_params_t sink_bp;

  dt_mask_id_t next_fid;
} bench_t;

static bench_t B;

static void _bench_init(void)
{
  memset(&B, 0, sizeof(B));
  B.next_fid = 100;

  // dt_iop_module_so_t::op is a char array, and dt_iop_module_is() reads the
  // SO's copy rather than the module's
  g_strlcpy(B.source_so.op, SOURCE_OP, sizeof(B.source_so.op));
  g_strlcpy(B.sink_so.op, SINK_OP, sizeof(B.sink_so.op));

  B.source.so = &B.source_so;
  B.sink.so = &B.sink_so;
  B.source.flags = flexi_fixture_flags;
  B.sink.flags = flexi_fixture_flags;
  g_strlcpy(B.source.op, SOURCE_OP, sizeof(B.source.op));
  g_strlcpy(B.sink.op, SINK_OP, sizeof(B.sink.op));
  B.source.dev = &B.dev;
  B.sink.dev = &B.dev;
  B.sink.blend_params = &B.sink_bp;
  B.dev.iop = g_list_append(NULL, &B.source);
  B.dev.iop = g_list_append(B.dev.iop, &B.sink);
  B.source_piece.module = &B.source;
  B.source_piece.enabled = TRUE;
  B.source.enabled = TRUE;
  B.sink_piece.module = &B.sink;
  B.sink_piece.enabled = TRUE;
  B.sink.enabled = TRUE;
  B.sink_piece.blendop_data = &B.sink_bp;

  B.pipe.nodes = g_list_append(NULL, &B.source_piece);
  B.pipe.nodes = g_list_append(B.pipe.nodes, &B.sink_piece);
}

static void _bench_cleanup(void)
{
  g_slist_free(B.source_piece.plan.raster_ids);
  g_list_free(B.pipe.nodes);
  B.pipe.nodes = NULL;
  g_list_free(B.dev.iop);
  g_list_free_full(B.dev.forms, (GDestroyNotify)dt_masks_free_form);
  B.dev.forms = NULL;
}

static dt_iop_colorspace_type_t _rgb(dt_iop_module_t *module, dt_dev_pixelpipe_t *pipe,
                                      dt_dev_pixelpipe_iop_t *piece)
{
  return IOP_CS_RGB;
}

static gboolean _requested(const dt_mask_id_t id)
{
  B.source_piece.pipe = B.sink_piece.pipe = &B.pipe;
  B.source.output_format = B.sink.output_format = default_output_format;
  B.source.input_colorspace = B.sink.input_colorspace = _rgb;
  B.source.output_colorspace = B.sink.output_colorspace = _rgb;
  dt_dev_pixelpipe_plan(&B.pipe, &B.dev, NULL);
  return dt_iop_is_raster_mask_stored(&B.source_piece, id);
}

/** the classic exclusive sink: the whole module blends through the raster mask */
static void _make_classic_sink(void)
{
  B.sink_bp.mask_mode = DEVELOP_MASK_ENABLED | DEVELOP_MASK_RASTER;
  B.sink_bp.mask_id = NO_MASKID;
  g_strlcpy(B.sink_bp.raster_mask_source, SOURCE_OP, sizeof(B.sink_bp.raster_mask_source));
  B.sink_bp.raster_mask_instance = 0;
  B.sink_bp.raster_mask_id = RASTER_ID;
}

static void _make_flexi_sink(const int instance)
{
  dt_masks_form_t *elem = dt_masks_create(DT_MASKS_RASTER);
  elem->formid = B.next_fid++;
  dt_masks_point_raster_t *rp = malloc(sizeof(dt_masks_point_raster_t));
  memset(rp, 0, sizeof(*rp));
  g_strlcpy(rp->source, SOURCE_OP, sizeof(rp->source));
  rp->instance = instance;
  rp->id = RASTER_ID;
  elem->points = g_list_append(NULL, rp);

  dt_masks_form_t *grp = dt_masks_create(DT_MASKS_GROUP);
  grp->formid = B.next_fid++;
  dt_masks_point_group_t *pt = malloc(sizeof(dt_masks_point_group_t));
  memset(pt, 0, sizeof(*pt));
  pt->formid = elem->formid;
  pt->parentid = grp->formid;
  pt->state = DT_MASKS_STATE_USE | DT_MASKS_STATE_SHOW;
  pt->opacity = 1.0f;
  pt->group_opacity = 1.0f;
  grp->points = g_list_append(NULL, dt_masks_marker_new(B.dev.forms, grp, 0));
  grp->points = g_list_append(grp->points, pt);

  B.dev.forms = g_list_append(B.dev.forms, elem);
  B.dev.forms = g_list_append(B.dev.forms, grp);

  B.sink_bp.mask_mode = DEVELOP_MASK_ENABLED | DEVELOP_MASK_MASK | DEVELOP_MASK_FLEXI;
  B.sink_bp.mask_id = grp->formid;
  B.pipe.forms = B.dev.forms;
}

/** drop the raster element from the flexi sink's group, leaving the group (and
    the module's mask mode) otherwise intact -- what removing the row does */
static void _drop_flexi_element(void)
{
  dt_masks_form_t *grp = dt_masks_get_from_id_ext(B.dev.forms, B.sink_bp.mask_id);
  assert_non_null(grp);
  g_list_free_full(grp->points, free);
  grp->points = NULL;
}

// ---------------------------------------------------------------------------
// transitions are evaluated by replanning the same pieces
static void test_disabled_and_absent(void **state)
{
  for(int flexi = 0; flexi < 2; flexi++)
  {
    _bench_init();
    if(flexi) _make_flexi_sink(0);
    else _make_classic_sink();
    dt_develop_blend_params_t stale = { 0 };
    B.sink.enabled = FALSE;
    B.sink.blend_params = &stale;
    assert_true(_requested(RASTER_ID));
    B.sink_piece.enabled = FALSE;
    assert_false(_requested(RASTER_ID));
    B.sink_piece.enabled = TRUE;
    assert_true(_requested(RASTER_ID));
    B.pipe.nodes = g_list_remove(B.pipe.nodes, &B.sink_piece);
    assert_false(_requested(RASTER_ID));
    _bench_cleanup();
  }
}

static void test_changed_reference(void **state)
{
  _bench_init();
  assert_false(_requested(RASTER_ID));
  _make_classic_sink();
  assert_true(_requested(RASTER_ID));
  B.sink_bp.mask_mode = DEVELOP_MASK_ENABLED | DEVELOP_MASK_MASK;
  assert_false(_requested(RASTER_ID));
  _make_classic_sink();
  g_strlcpy(B.sink_bp.raster_mask_source, "colorin", sizeof(B.sink_bp.raster_mask_source));
  assert_false(_requested(RASTER_ID));
  _bench_cleanup();

  _bench_init();
  _make_flexi_sink(1);
  assert_false(_requested(RASTER_ID));
  B.source_piece.multi_priority = 1;
  assert_true(_requested(RASTER_ID));
  _drop_flexi_element();
  assert_false(_requested(RASTER_ID));
  B.sink_bp.mask_id = NO_MASKID;
  assert_false(_requested(RASTER_ID));
  B.sink_bp.mask_id = 9999;
  assert_false(_requested(RASTER_ID));
  _bench_cleanup();
}

static void test_renumber(void **state)
{
  _bench_init();
  _make_classic_sink();
  dt_develop_blend_params_t committed = B.sink_bp;
  dt_dev_module_edit_t edit = { .blend_params = &committed };
  B.dev.edits = g_list_append(NULL, &edit);
  dt_develop_blend_params_t old = B.sink_bp;
  dt_develop_blend_params_t other = B.sink_bp;
  other.raster_mask_instance = 2;
  _make_flexi_sink(0);
  dt_dev_history_item_t a = { .module = &B.sink, .blend_params = &old,
                               .forms = dt_masks_dup_forms_deep(B.dev.forms, NULL) };
  dt_dev_history_item_t b = { .module = &B.sink, .blend_params = &other };
  B.dev.history = g_list_append(NULL, &a);
  B.dev.history = g_list_append(B.dev.history, &b);
  dt_iop_module_t added = { .so = B.source.so, .dev = &B.dev };
  dt_iop_update_multi_priority(&added, 1);
  assert_int_equal(old.raster_mask_instance, 0);
  dt_iop_update_multi_priority(&B.source, 3);
  B.source_piece.multi_priority = B.source.multi_priority;
  assert_int_equal(committed.raster_mask_instance, 3);
  assert_int_equal(old.raster_mask_instance, 3);
  assert_int_equal(other.raster_mask_instance, 2);
  assert_true(_requested(RASTER_ID));
  B.pipe.forms = a.forms;
  assert_true(_requested(RASTER_ID));
  g_list_free_full(a.forms, (GDestroyNotify)dt_masks_free_form);
  g_list_free(B.dev.history);
  g_list_free(B.dev.edits);
  _bench_cleanup();
}

static void test_render_uses_the_planned_consumers(void **state)
{
  _bench_init();
  _make_classic_sink();
  B.sink.enabled = FALSE;
  assert_true(_requested(RASTER_ID));
  assert_ptr_equal(dt_dev_pixelpipe_raster_source(&B.sink_piece, SOURCE_OP, 0), &B.source_piece);
  assert_null(dt_dev_pixelpipe_raster_source(&B.sink_piece, SOURCE_OP, 1));
  assert_false(_requested(RASTER_ID + 1));
  B.sink_bp.raster_mask_instance++;
  assert_false(_requested(RASTER_ID));
  B.sink_bp.raster_mask_instance--;
  B.sink_piece.enabled = FALSE;
  assert_false(_requested(RASTER_ID));
  B.pipe.store_all_raster_masks = TRUE;
  assert_true(_requested(RASTER_ID));
  B.source_piece.enabled = FALSE;
  assert_false(_requested(RASTER_ID));
  _bench_cleanup();
}

static void test_render_uses_the_forms_snapshot(void **state)
{
  _bench_init();
  _make_flexi_sink(0);
  B.pipe.forms = dt_masks_dup_forms_deep(B.dev.forms, NULL);
  _drop_flexi_element();
  assert_true(_requested(RASTER_ID));
  assert_false(_requested(RASTER_ID + 1));
  B.source.multi_priority++;
  assert_true(_requested(RASTER_ID));
  B.source_piece.multi_priority++;
  assert_false(_requested(RASTER_ID));
  B.source_piece.multi_priority--;
  B.pipe.nodes = g_list_reverse(B.pipe.nodes);
  assert_false(_requested(RASTER_ID));
  g_list_free_full(B.pipe.forms, (GDestroyNotify)dt_masks_free_form);
  _bench_cleanup();
}

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_render_uses_the_planned_consumers),
    cmocka_unit_test(test_render_uses_the_forms_snapshot),
    cmocka_unit_test(test_disabled_and_absent),
    cmocka_unit_test(test_changed_reference),
    cmocka_unit_test(test_renumber),
  };
  return cmocka_run_group_tests(tests, NULL, NULL);
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
