/*
    This file is part of darktable,
    Copyright (C) 2013-2026 darktable developers.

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

#include "common/debug.h"
#include "control/conf.h"
#include "control/control.h"
#include "develop/blend.h"
#include "develop/imageop.h"
#include "develop/masks.h"
#include "develop/masks/group_internal.h"
#include "halide/kernels.h"

static int _group_events_mouse_scrolled(dt_iop_module_t *module,
                                        const float pzx,
                                        const float pzy,
                                        const int up,
                                        const uint32_t state,
                                        dt_masks_form_t *form,
                                        const int unused1,
                                        dt_masks_form_gui_t *gui,
                                        const int unused)
{
  if(gui->group_edited >= 0)
  {
    // we get the form
    dt_masks_point_group_t *fpt = g_list_nth_data(form->points, gui->group_edited);
    // the canvas list can be rebuilt between a press and its release (a
    // selection change narrowing solo edit, say): the index then names nothing
    if(!fpt) return 0;
    dt_masks_form_t *sel = dt_masks_get_from_id(darktable.develop, fpt->formid);
    if(!sel || !sel->functions) return 0;

    return sel->functions->mouse_scrolled(module, pzx, pzy, up, state, sel, fpt->parentid,
                                          gui, gui->group_edited);
  }
  return 0;
}

static int _group_events_mouse_moved(dt_iop_module_t *module,
                                     const float pzx,
                                     const float pzy,
                                     const double pressure,
                                     const int which,
                                     const float zoom_scale,
                                     dt_masks_form_t *form,
                                     const int unused1,
                                     dt_masks_form_gui_t *gui,
                                     const int unused2);
static inline gboolean _is_handling_form(dt_masks_form_gui_t *gui);

static int _group_events_button_pressed(dt_iop_module_t *module,
                                        const float pzx,
                                        const float pzy,
                                        const double pressure,
                                        const int which,
                                        const int type,
                                        const uint32_t state,
                                        dt_masks_form_t *form,
                                        const int unused1,
                                        dt_masks_form_gui_t *gui,
                                        const int unused2)
{
  // the shape under the pointer is only picked as the pointer moves, so a
  // canvas rebuilt since knows none. Pick it here, or the press lands on
  // empty canvas
  if(gui->group_selected < 0 && !_is_handling_form(gui))
    _group_events_mouse_moved(module, pzx, pzy, pressure, state,
                              dt_dev_get_zoom_scale_full(), form, 0, gui, 0);

  // a plain click on empty canvas selects nothing, group included
  if(gui->group_selected < 0 && which == GDK_BUTTON_PRIMARY && type == GDK_BUTTON_PRESS)
    dt_iop_gui_blend_masks_clear_selection(module);

  if(gui->group_edited != gui->group_selected)
  {
    // we set the selected form in edit mode
    gui->group_edited = gui->group_selected;
    // we initialise some variable
    gui->dx = gui->dy = 0.0f;
    gui->form_selected = FALSE;
    gui->border_selected = FALSE;
    gui->form_dragging = FALSE;
    gui->form_rotating = FALSE;
    gui->source_rotating = FALSE;
    gui->counter_rotate_source = FALSE;
    gui->pivot_selected = FALSE;
    gui->point_border_selected = -1;
    gui->seg_selected = -1;
    gui->point_selected = -1;
    gui->feather_selected = -1;
    gui->point_border_dragging = -1;
    gui->seg_dragging = -1;
    gui->feather_dragging = -1;
    gui->point_dragging = -1;

    dt_control_queue_redraw_center();
    return 1;
  }
  if(gui->group_edited >= 0)
  {
    // we get the form
    dt_masks_point_group_t *fpt = g_list_nth_data(form->points, gui->group_edited);
    if(!fpt) return 0;
    dt_masks_form_t *sel = dt_masks_get_from_id(darktable.develop, fpt->formid);
    if(!sel) return 0;
    if(sel->functions)
    {
      // did we asked for feather only?
      if(dt_modifier_is(state, GDK_SHIFT_MASK) ^ gui->select_only_border)
      {
        // then make sure we try to select the feather point
        gui->select_only_border = dt_modifier_is(state, GDK_SHIFT_MASK);
        // no dt_dev_get_zoom_scale_full(): global_mutex under history_mutex can deadlock
        dt_dev_viewport_t *port = &darktable.develop->full;
        const float zoom_scale =
          dt_dev_get_zoom_scale(port, port->zoom, 1 << port->closeup, TRUE);
        sel->functions->mouse_moved(module, pzx, pzy, pressure,
                                    which, zoom_scale, sel, fpt->parentid,
                                    gui, gui->group_edited);
      }

      return sel->functions->button_pressed(module, pzx, pzy, pressure, which, type, state,
                                            sel, fpt->parentid, gui, gui->group_edited);
    }
  }
  return 0;
}

static int _group_events_button_released(dt_iop_module_t *module,
                                         const float pzx,
                                         const float pzy,
                                         const int which,
                                         const uint32_t state,
                                         dt_masks_form_t *form,
                                         const int unused1,
                                         dt_masks_form_gui_t *gui,
                                         const int unused2)
{
  if(gui->group_edited >= 0)
  {
    // we get the form
    dt_masks_point_group_t *fpt = g_list_nth_data(form->points, gui->group_edited);
    if(!fpt) return 0;
    dt_masks_form_t *sel = dt_masks_get_from_id(darktable.develop, fpt->formid);
    if(!sel || !sel->functions) return 0;

    return sel->functions->button_released(module, pzx, pzy, which, state, sel,
                                           fpt->parentid, gui, gui->group_edited);
  }
  return 0;
}

static inline gboolean _is_handling_form(dt_masks_form_gui_t *gui)
{
  return gui->form_dragging
    || gui->source_dragging
    || gui->gradient_toggling
    || gui->form_rotating
    || gui->source_rotating
    || (gui->point_edited != -1)
    || (gui->point_dragging != -1)
    || (gui->feather_dragging != -1)
    || (gui->point_border_dragging != -1)
    || (gui->seg_dragging != -1);
}

// highlight the hovered shape's row in the panel (or its folded cluster's
// header), or clear it for INVALID_MASKID, when the hovered shape changes
static void _group_hover_form(dt_iop_module_t *module,
                              dt_masks_form_gui_t *gui,
                              const dt_mask_id_t formid)
{
  if(gui->canvas_hover_formid == formid) return;
  gui->canvas_hover_formid = formid;
  dt_iop_gui_blend_masks_hover_form(module, formid);
}

// does the cursor sit on any editable part of the form whose selection flags
// were just refreshed? mirrors what the per-form mouse_moved implementations set
static gboolean _form_under_cursor(const dt_masks_form_gui_t *gui)
{
  return gui->form_selected
    || gui->border_selected
    || gui->source_selected
    || gui->pivot_selected
    || gui->point_selected >= 0
    || gui->feather_selected >= 0
    || gui->seg_selected >= 0
    || gui->point_border_selected >= 0;
}

static int _group_events_mouse_moved(dt_iop_module_t *module,
                                     const float pzx,
                                     const float pzy,
                                     const double pressure,
                                     const int which,
                                     const float zoom_scale,
                                     dt_masks_form_t *form,
                                     const int unused1,
                                     dt_masks_form_gui_t *gui,
                                     const int unused2)
{
  const float as = dt_masks_sensitive_dist(zoom_scale);

  // the outlines hit-testing reads are made when the canvas is drawn: after a
  // rebuild (dt_masks_change_form_gui) there are none until the next draw, and a hover
  // or press before it would find nothing under the pointer. A no-op while
  // they are current
  if(!gui->creation) dt_masks_gui_form_test_create(form, gui, module);

  // we first don't do anything if we are inside a scrolling session

  if(gui->scrollx != 0.0f && gui->scrolly != 0.0f)
  {
    const float as2 = 0.015f / zoom_scale;
    if((gui->scrollx - pzx < as2 && gui->scrollx - pzx > -as2)
       && (gui->scrolly - pzy < as2 && gui->scrolly - pzy > -as2))
      return 1;
    gui->scrollx = gui->scrolly = 0.0f;
  }

  // if a form is in edit mode and we are dragging, don't try to
  // select another form
  if(gui->group_edited >= 0 && _is_handling_form(gui))
  {
    // we get the form
    dt_masks_point_group_t *fpt = g_list_nth_data(form->points, gui->group_edited);
    if(!fpt) return 0;
    dt_masks_form_t *sel = dt_masks_get_from_id(darktable.develop, fpt->formid);
    if(!sel) return 0;

    int rep = 0;
    if(sel->functions)
      rep = sel->functions->mouse_moved(module, pzx, pzy, pressure, which, zoom_scale, sel, fpt->parentid,
                                        gui, gui->group_edited);

    if(rep) return 1;
    // if a point is in state editing, then we don't want that another
    // form can be selected
    if(gui->point_edited >= 0)
    {
      // the code below that syncs the row highlight is skipped while a node
      // holds the selection, so sync it here from the hover flags the call
      // above set. Otherwise canvas_hover_formid stays on the last shape and
      // keeps the panel's halo off (_flexi_shape_highlighted in gui/gtk.c)
      _group_hover_form(module, gui, _form_under_cursor(gui) ? sel->formid : INVALID_MASKID);
      return 0;
    }
  }

  // now we check if we are near a form
  int pos = 0;
  gui->form_selected = gui->border_selected = FALSE;
  gui->source_selected = gui->source_dragging = FALSE;
  gui->pivot_selected = FALSE;
  gui->feather_selected = -1;
  gui->point_edited = gui->point_selected = -1;
  gui->seg_selected = -1;
  gui->point_border_selected = -1;
  gui->group_edited = gui->group_selected = -1;
  gui->select_only_border = dt_modifier_is(which, GDK_SHIFT_MASK);

  dt_masks_form_t *sel = NULL;
  dt_masks_point_group_t *sel_fpt = NULL;
  int sel_pos = 0;
  float sel_dist = FLT_MAX;

  for(GList *fpts = form->points; fpts; fpts = g_list_next(fpts))
  {
    dt_masks_point_group_t *fpt = fpts->data;
    dt_masks_form_t *frm = dt_masks_get_from_id(darktable.develop, fpt->formid);
    // a hidden or disabled shape draws no outline and cannot be edited on the
    // canvas: it is never the shape under the cursor
    if(fpt->state & (DT_MASKS_STATE_HIDDEN | DT_MASKS_STATE_DISABLE))
    {
      pos++;
      continue;
    }
    int inside, inside_border, near, inside_source;
    float dist = FLT_MAX;
    inside = inside_border = inside_source = 0;
    near = -1;

    float wd, ht;
    dt_masks_get_image_size(&wd, &ht, NULL, NULL);
    const float xx = pzx * wd,
                yy = pzy * ht;
    if(frm && frm->functions && frm->functions->get_distance)
      frm->functions->get_distance(xx, yy, as, gui, pos, g_list_length(frm->points),
                                   &inside, &inside_border, &near, &inside_source, &dist);

    if(inside || inside_border || near >= 0 || inside_source)
    {
      if(sel_dist > dist)
      {
        sel = frm;
        sel_dist = dist;
        sel_pos = pos;
        sel_fpt = fpt;
      }
    }
    pos++;
  }

  if(sel && sel->functions)
  {
    gui->group_edited = gui->group_selected = sel_pos;
    _group_hover_form(module, gui, sel_fpt->formid);
    return sel->functions->mouse_moved(module, pzx, pzy, pressure, which, zoom_scale,
                                       sel, sel_fpt->parentid, gui, gui->group_edited);
  }

  // nothing under the cursor: drop the list row hover highlight
  _group_hover_form(module, gui, INVALID_MASKID);

  return 0;
}

// does the panel list `ids` name this shape, or the group holding it? The
// panel's hover (gui->panel_hover_formids: a row or a cluster header), its
// solo highlight (gui->solo_formids, which stays whatever the pointer does)
// and its multiple selection (gui->picked_formids, likewise) are such lists.
// `parentid` makes the row of a group highlight all of its members
static gboolean _panel_lists(const GList *ids,
                             const dt_mask_id_t formid,
                             const dt_mask_id_t parentid)
{
  for(const GList *l = ids; l; l = g_list_next(l))
  {
    const dt_mask_id_t id = GPOINTER_TO_INT(l->data);
    if(id == formid || id == parentid) return TRUE;
  }
  return FALSE;
}

void dt_group_events_post_expose(cairo_t *cr,
                                 const float zoom_scale,
                                 dt_masks_form_t *form,
                                 dt_masks_form_gui_t *gui)
{
  // base_sel is the canvas hover: the shape currently under the cursor (or -1).
  // A hovered shape always wins; the persistent panel selection is only drawn
  // when nothing at all is being hovered (no canvas hover, no list-row hover).
  const int base_sel = gui->group_selected;
  const gboolean any_list_hover = gui->panel_hover_formids != NULL;

  int pos = 0;
  for(GList *fpts = form->points; fpts; fpts = g_list_next(fpts))
  {
    dt_masks_point_group_t *fpt = fpts->data;
    dt_masks_form_t *sel = dt_masks_get_from_id(darktable.develop, fpt->formid);
    if(!sel) return;
    // a hidden or disabled shape draws nothing, as it renders nothing. Only the
    // draw is skipped, so that pos stays in step with gui->points
    if(sel->functions && !(fpt->state & (DT_MASKS_STATE_HIDDEN | DT_MASKS_STATE_DISABLE)))
    {
      // decide whether this shape draws its own highlight (feather + anchors) by
      // posing as the selected group member for the duration of its post_expose
      // call only: a hovered list row/cluster member, else -- when nothing is
      // hovered -- the persistently selected shape.
      int eff = base_sel;
      // a row hover must look like a canvas hover, which takes two flags:
      // group_selected brings out the feather and the anchors, form_selected
      // the bold outline (the `selected` test in circle.c's post_expose and
      // the other shapes'). Both are set for this one call only, so nothing
      // outside the draw sees a hover the pointer never made
      gboolean bold = FALSE;
      if(_panel_lists(gui->panel_hover_formids, fpt->formid, fpt->parentid))
      {
        eff = pos;
        bold = TRUE;
      }
      else if(_panel_lists(gui->solo_formids, fpt->formid, fpt->parentid)
              || _panel_lists(gui->picked_formids, fpt->formid, fpt->parentid))
        eff = pos;
      else if(!any_list_hover && base_sel < 0
              && dt_is_valid_maskid(gui->panel_selected_formid)
              && (fpt->formid == gui->panel_selected_formid
                  || fpt->parentid == gui->panel_selected_formid))
        eff = pos;
      const gboolean base_form_selected = gui->form_selected;
      gui->group_selected = eff;
      if(bold) gui->form_selected = TRUE;
      sel->functions->post_expose(cr, zoom_scale, gui, pos, g_list_length(sel->points));
      gui->group_selected = base_sel;
      if(bold) gui->form_selected = base_form_selected;
    }
    pos++;
  }
}

static void _inverse_mask(const dt_iop_module_t *const module,
                          const dt_dev_pixelpipe_iop_t *const piece,
                          dt_masks_form_t *const form,
                          float **buffer,
                          int *width,
                          int *height,
                          int *posx,
                          int *posy)
{
  // we create a new buffer
  const int wt = piece->iwidth;
  const int ht = piece->iheight;
  float *buf = dt_alloc_align_float((size_t)ht * wt);

  // we fill this buffer
  for(int yy = 0; yy < MIN(*posy, ht); yy++)
  {
    for(int xx = 0; xx < wt; xx++) buf[(size_t)yy * wt + xx] = 1.0f;
  }

  for(int yy = MAX(*posy, 0); yy < MIN(ht, (*posy) + (*height)); yy++)
  {
    for(int xx = 0; xx < MIN((*posx), wt); xx++)
      buf[(size_t)yy * wt + xx] = 1.0f;
    for(int xx = MAX((*posx), 0); xx < MIN(wt, (*posx) + (*width)); xx++)
      buf[(size_t)yy * wt + xx] = 1.0f - (*buffer)[((size_t)yy - (*posy)) * (*width) + xx - (*posx)];
    for(int xx = MAX((*posx) + (*width), 0); xx < wt; xx++)
      buf[(size_t)yy * wt + xx] = 1.0f;
  }

  for(int yy = MAX((*posy) + (*height), 0); yy < ht; yy++)
  {
    for(int xx = 0; xx < wt; xx++) buf[(size_t)yy * wt + xx] = 1.0f;
  }

  // we free the old buffer
  dt_free_align(*buffer);
  (*buffer) = buf;

  // we return correct values for positions;
  *posx = *posy = 0;
  *width = wt;
  *height = ht;
}

static int _group_get_mask(const dt_iop_module_t *const module,
                           const dt_dev_pixelpipe_iop_t *const piece,
                           dt_masks_form_t *const form,
                           float **buffer,
                           int *width,
                           int *height,
                           int *posx,
                           int *posy)
{
  // we allocate buffers and values
  const guint nb = g_list_length(form->points);
  if(nb == 0) return 0;

  float **bufs = calloc(nb, sizeof(float *));
  int *w = malloc(sizeof(int) * nb);
  int *h = malloc(sizeof(int) * nb);
  int *px = malloc(sizeof(int) * nb);
  int *py = malloc(sizeof(int) * nb);
  int *ok = malloc(sizeof(int) * nb);
  int *states = malloc(sizeof(int) * nb);
  float *op = malloc(sizeof(float) * nb);

  // and we get all masks
  int pos = 0;
  int nb_ok = 0;
  for(GList *fpts = form->points; fpts; fpts = g_list_next(fpts))
  {
    dt_masks_point_group_t *fpt = fpts->data;
    dt_masks_form_t *sel = dt_masks_get_from_id_ext(piece->pipe->forms, fpt->formid);
    // a hidden or disabled shape contributes nothing
    if(sel && !(fpt->state & (DT_MASKS_STATE_HIDDEN | DT_MASKS_STATE_DISABLE)))
    {
      ok[pos] = dt_masks_get_mask(module, piece, sel, &bufs[pos],
                                  &w[pos], &h[pos], &px[pos], &py[pos]);
      if(fpt->state & DT_MASKS_STATE_INVERSE)
      {
        double start = dt_get_wtime();
        _inverse_mask(module, piece, sel, &bufs[pos], &w[pos], &h[pos], &px[pos], &py[pos]);
        dt_print(DT_DEBUG_MASKS | DT_DEBUG_PERF,
                 "[masks %s] inverse took %0.04f sec",
                 sel->name, dt_get_lap_time(&start));
      }
      op[pos] = fpt->opacity;
      states[pos] = fpt->state;
      if(ok[pos]) nb_ok++;
    }
    else
    {
      // hidden or missing form: takes no slot in the composite
      ok[pos] = 0;
    }
    pos++;
  }
  if(nb_ok == 0) goto error;

  // now we get the min, max, width, height of the final mask
  int l = INT_MAX, r = INT_MIN, t = INT_MAX, b = INT_MIN;
  for(int i = 0; i < nb; i++)
  {
    if(!ok[i]) continue;
    l = MIN(l, px[i]);
    t = MIN(t, py[i]);
    r = MAX(r, px[i] + w[i]);
    b = MAX(b, py[i] + h[i]);
  }
  *posx = l;
  *posy = t;
  *width = r - l;
  *height = b - t;

  // we allocate the buffer
  *buffer = dt_alloc_align_float((size_t)(r - l) * (b - t));

  // and we copy each buffer inside, row by row
  // the first *visible* shape always composites as a plain copy onto the
  // (uninitialized) buffer, whatever its explicit operator, so that no
  // operator reads the uninitialized values
  gboolean first_visible = TRUE;
  for(int i = 0; i < nb; i++)
  {
    if(!ok[i]) continue; // hidden/missing form: nothing to composite
    double start = dt_get_debug_wtime();
    if(!first_visible && (states[i] & (DT_MASKS_STATE_UNION | DT_MASKS_STATE_SUM)))
    {
      for(int y = 0; y < h[i]; y++)
      {
        for(int x = 0; x < w[i]; x++)
        {
          (*buffer)[(py[i] + y - t) * (r - l) + px[i] + x - l]
              = fmaxf((*buffer)[(py[i] + y - t) * (r - l) + px[i] + x - l],
                      bufs[i][y * w[i] + x] * op[i]);
        }
      }
    }
    else if(!first_visible && (states[i] & DT_MASKS_STATE_INTERSECTION))
    {
      for(int y = 0; y < b - t; y++)
      {
        for(int x = 0; x < r - l; x++)
        {
          const float b1 = (*buffer)[y * (r - l) + x];
          float b2 = 0.0f;
          if(y + t - py[i] >= 0
             && y + t - py[i] < h[i]
             && x + l - px[i] >= 0
             && x + l - px[i] < w[i])
            b2 = bufs[i][(y + t - py[i]) * w[i] + x + l - px[i]];
          if(b1 > 0.0f && b2 > 0.0f)
            (*buffer)[y * (r - l) + x] = fminf(b1, b2 * op[i]);
          else
            (*buffer)[y * (r - l) + x] = 0.0f;
        }
      }
    }
    else if(!first_visible && (states[i] & DT_MASKS_STATE_DIFFERENCE))
    {
      for(int y = 0; y < h[i]; y++)
      {
        for(int x = 0; x < w[i]; x++)
        {
          const float b1 = (*buffer)[(py[i] + y - t) * (r - l) + px[i] + x - l];
          const float b2 = bufs[i][y * w[i] + x] * op[i];
          if(b1 > 0.0f && b2 > 0.0f)
            (*buffer)[(py[i] + y - t) * (r - l) + px[i] + x - l] = b1 * (1.0f - b2);
        }
      }
    }
    else if(!first_visible && (states[i] & DT_MASKS_STATE_EXCLUSION))
    {
      for(int y = 0; y < h[i]; y++)
      {
        for(int x = 0; x < w[i]; x++)
        {
          const float b1 = (*buffer)[(py[i] + y - t) * (r - l) + px[i] + x - l];
          const float b2 = bufs[i][y * w[i] + x] * op[i];
          if(b1 > 0.0f && b2 > 0.0f)
            (*buffer)[(py[i] + y - t) * (r - l) + px[i] + x - l] =
              fmaxf((1.0f - b1) * b2, b1 * (1.0f - b2));
          else
            (*buffer)[(py[i] + y - t) * (r - l) + px[i] + x - l]
                = fmaxf((*buffer)[(py[i] + y - t) * (r - l) + px[i] + x - l],
                        bufs[i][y * w[i] + x] * op[i]);
        }
      }
    }
    else // if we are here, this mean that we just have to copy the shape and null other parts
    {
      for(int y = 0; y < b - t; y++)
      {
        for(int x = 0; x < r - l; x++)
        {
          float b2 = 0.0f;
          if(y + t - py[i] >= 0
             && y + t - py[i] < h[i]
             && x + l - px[i] >= 0
             && x + l - px[i] < w[i])
            b2 = bufs[i][(y + t - py[i]) * w[i] + x + l - px[i]];
          (*buffer)[y * (r - l) + x] = b2 * op[i];
        }
      }
    }

    dt_print(DT_DEBUG_MASKS | DT_DEBUG_PERF,
             "[masks %d] combine took %0.04f sec",
             i, dt_get_lap_time(&start));
    first_visible = FALSE;
  }

  free(op);
  free(states);
  free(ok);
  free(py);
  free(px);
  free(h);
  free(w);
  for(int i = 0; i < nb; i++) dt_free_align(bufs[i]);
  free(bufs);
  return 1;

error:
  free(op);
  free(states);
  free(ok);
  free(py);
  free(px);
  free(h);
  free(w);
  for(int i = 0; i < nb; i++) dt_free_align(bufs[i]);
  free(bufs);
  return 0;
}

static dt_masks_combine_t _operator(const int state)
{
  if(state & DT_MASKS_STATE_UNION) return DT_MASKS_COMBINE_MAXIMUM;
  if(state & (DT_MASKS_STATE_INTERSECTION | DT_MASKS_STATE_FLEXI_MINIMUM)) return DT_MASKS_COMBINE_MINIMUM;
  if(state & DT_MASKS_STATE_FLEXI_SCREEN) return DT_MASKS_COMBINE_SCREEN;
  if(state & DT_MASKS_STATE_FLEXI_PRODUCT) return DT_MASKS_COMBINE_PRODUCT;
  if(state & (DT_MASKS_STATE_SUM | DT_MASKS_STATE_FLEXI_SUM)) return DT_MASKS_COMBINE_SUM;
  if(state & (DT_MASKS_STATE_DIFFERENCE | DT_MASKS_STATE_FLEXI_DIFFERENCE)) return DT_MASKS_COMBINE_DIFFERENCE;
  if(state & (DT_MASKS_STATE_EXCLUSION | DT_MASKS_STATE_FLEXI_EXCLUSION)) return DT_MASKS_COMBINE_EXCLUSION;
  return DT_MASKS_COMBINE_REPLACE;
}

static gboolean _refine_member(const dt_dev_pixelpipe_iop_t *piece,
                                const dt_masks_point_group_t *m, const gboolean flexi)
{
  if(!flexi) return m->refinement.enabled != 0;
  return m->refinement.enabled == DT_MASKS_REFINE_ELEMENT
    && !dt_masks_refine_bypass_lookup(&piece->refine_bypass, dt_masks_refine_key_element(m->formid));
}

static gboolean _refine_group(const dt_dev_pixelpipe_iop_t *piece, const dt_masks_point_group_t *head)
{
  return head && head->refinement.enabled == DT_MASKS_REFINE_GROUP
    && !dt_masks_refine_bypass_lookup(&piece->refine_bypass, dt_masks_refine_key_group(head->formid));
}

static void _release_plane(dt_dev_coverage_t *d)
{
  if(!d->plane) return;
  const halide_dimension_t *const shape = d->plane->shape;
  d->pipe->mask_cache_size -= sizeof(float) * shape[0].extent * shape[1].extent;
  g_clear_pointer(&d->plane, dt_halide_free);
}

static void _release_coverage(gpointer data)
{
  _release_plane(data);
  g_free(data);
}

static dt_dev_drawn_t *_drawing(GHashTable *table, const dt_mask_id_t id)
{
  return table ? g_hash_table_lookup(table, GINT_TO_POINTER(id)) : NULL;
}

static void _request_drawn(dt_dev_pixelpipe_iop_t *piece, GHashTable *previous, const dt_mask_id_t id,
                           const dt_hash_t key, const gboolean prefix, const GList *resume)
{
  dt_dev_drawn_t *const bound = _drawing(piece->drawn, id);
  if(bound)
  {
    bound->value->shared = TRUE;
    return;
  }
  dt_dev_pixelpipe_t *const pipe = piece->pipe;
  if(!pipe->coverage)
    pipe->coverage = g_hash_table_new_full(g_int64_hash, g_int64_equal, NULL, _release_coverage);
  dt_dev_coverage_t *value = g_hash_table_lookup(pipe->coverage, &key);
  if(value)
    value->shared = TRUE;
  else
  {
    value = previous ? g_hash_table_lookup(previous, &key) : NULL;
    if(value)
      g_hash_table_steal(previous, &key);
    else
    {
      value = g_new0(dt_dev_coverage_t, 1);
      value->pipe = pipe;
      value->key = key;
    }
    value->shared = FALSE;
    g_hash_table_insert(pipe->coverage, &value->key, value);
  }

  // the same plane can be a complete result here and a prefix in another blend
  if(!piece->drawn)
    piece->drawn = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, g_free);
  dt_dev_drawn_t *const d = g_new(dt_dev_drawn_t, 1);
  *d = (dt_dev_drawn_t){ .value = value, .prefix = prefix, .resume = resume };
  g_hash_table_insert(piece->drawn, GINT_TO_POINTER(id), d);
}

// only the initial run of drawings can be folded without the running
// accumulator. Later members must keep their place even for exclusion
static dt_hash_t _plan_drawn(dt_dev_pixelpipe_iop_t *piece, GHashTable *previous,
                             dt_masks_form_t *form, const gboolean flexi, const int depth)
{
  GList *const forms = piece->pipe->forms;
  if(form->type & (DT_MASKS_PARAMETRIC | DT_MASKS_RASTER | DT_MASKS_PIXEL_FORMS)) return DT_INVALID_HASH;
  if(!(form->type & DT_MASKS_GROUP))
  {
    const dt_iop_roi_t *const roi = &piece->processed_roi_out;
    dt_hash_t key = piece->plan.drawn_grid;
    if(form->type & (DT_MASKS_CIRCLE | DT_MASKS_ELLIPSE | DT_MASKS_GRADIENT))
    {
      const int step = dt_masks_grid_spacing(roi->scale);
      const int phase[] = { (roi->x % step + step) % step, (roi->y % step + step) % step };
      key = dt_hash(key, phase, sizeof(phase));
    }
    else
      // strokes and paths clip their geometry to the window before drawing
      key = dt_hash(key, roi, sizeof(*roi));
    return dt_masks_group_hash_ext(key, form, forms);
  }
  const dt_masks_point_group_t *const head = flexi ? dt_masks_group_marker(form) : NULL;
  if(depth > DT_MASKS_NESTING_MAX || (flexi && (!head || (head->state & DT_MASKS_STATE_OP_BYPASS))))
    return piece->plan.drawn_grid;

  const int op = head ? head->state & DT_MASKS_STATE_FLEXI_OP : 0;
  dt_hash_t prefix = piece->plan.drawn_grid;
  gboolean populated = FALSE;
  for(const GList *l = head ? form->points->next : form->points; l; l = l->next)
  {
    const dt_masks_point_group_t *const m = l->data;
    if(m->state & (DT_MASKS_STATE_HIDDEN | DT_MASKS_STATE_DISABLE)) continue;
    dt_masks_form_t *const child = dt_masks_get_from_id_ext(forms, m->formid);
    if(!child) continue;
    const dt_hash_t member = _plan_drawn(piece, previous, child, flexi, depth + 1);
    if(prefix && member && !_refine_member(piece, m, flexi))
    {
      // a flexi group starts with its first member regardless of the later operator
      if(head && !populated && !(m->state & DT_MASKS_STATE_INVERSE) && m->opacity == 1.f)
        prefix = member;
      else
      {
        prefix = dt_hash(prefix, &op, sizeof(op));
        prefix = dt_hash(prefix, &member, sizeof(member));
        prefix = dt_hash(prefix, &m->state, sizeof(m->state));
        prefix = dt_hash(prefix, &m->opacity, sizeof(m->opacity));
      }
      populated = TRUE;
      continue;
    }
    if(prefix && populated) _request_drawn(piece, previous, form->formid, prefix, TRUE, l);
    prefix = DT_INVALID_HASH;
    if(member) _request_drawn(piece, previous, child->formid, member, FALSE, NULL);
  }

  if(prefix && head)
  {
    if(_refine_group(piece, head))
    {
      if(populated) _request_drawn(piece, previous, form->formid, prefix, TRUE, NULL);
      return DT_INVALID_HASH;
    }
    if((head->state & DT_MASKS_STATE_OP_INVERT) || head->group_opacity != 1.f)
    {
      prefix = dt_hash(prefix, &head->state, sizeof(head->state));
      prefix = dt_hash(prefix, &head->group_opacity, sizeof(head->group_opacity));
    }
  }
  return prefix;
}

void dt_masks_prepare_drawn(dt_dev_pixelpipe_iop_t *piece, GHashTable *previous)
{
  const dt_develop_blend_params_t *const bp = piece->blendop_data;
  GList *const forms = piece->pipe->forms;
  const dt_mask_id_t id = piece->plan.drawn_grid ? dt_develop_blend_mask_group_id(piece->module, bp) : NO_MASKID;
  dt_masks_form_t *const root = id ? dt_masks_get_from_id_ext(forms, id) : NULL;
  if(root)
  {
    const dt_hash_t key = _plan_drawn(piece, previous, root, bp->mask_mode & DEVELOP_MASK_FLEXI, 0);
    if(key) _request_drawn(piece, previous, id, key, FALSE, NULL);
  }

  // a repair reads individual shapes in order, even with blending disabled
  if(bp->mask_id && (piece->module->flags() & IOP_FLAGS_NO_MASKS))
  {
    const dt_masks_form_t *const group = dt_masks_get_from_id_ext(forms, bp->mask_id);
    // each repair sizes its own window when the operation runs
    dt_hash_t grid = dt_hash(piece->plan.geometry, piece->module->op, strlen(piece->module->op));
    grid = dt_hash(grid, &piece->multi_priority, sizeof(piece->multi_priority));
    if(group && (group->type & DT_MASKS_GROUP))
      for(const GList *l = group->points; l; l = l->next)
      {
        const dt_masks_point_group_t *const m = l->data;
        dt_masks_form_t *const form = dt_masks_get_from_id_ext(forms, m->formid);
        if(!form || !(form->type & (DT_MASKS_CIRCLE | DT_MASKS_ELLIPSE | DT_MASKS_PATH | DT_MASKS_BRUSH)))
          continue;
        const dt_hash_t key = dt_masks_group_hash_ext(grid, form, forms);
        _request_drawn(piece, previous, -form->formid, key, FALSE, NULL);
      }
  }
}

dt_halide_buffer_t *dt_masks_get_repair(const dt_dev_pixelpipe_iop_t *piece, const dt_mask_id_t id,
                                        const dt_iop_roi_t *window, size_t *count)
{
  dt_dev_drawn_t *const drawing = _drawing(piece->drawn, -id);
  dt_dev_coverage_t *const d = drawing ? drawing->value : NULL;
  if(!d || !d->plane) return NULL;
  if(window && memcmp(&d->window, window, sizeof(*window)))
  {
    _release_plane(d);
    return NULL;
  }
  if(count) *count = d->count;
  return dt_halide_ref(d->plane);
}

dt_halide_buffer_t *dt_masks_bind_repair(const dt_dev_pixelpipe_iop_t *piece, const dt_mask_id_t id,
                                         const dt_iop_roi_t *window, float *mask, const size_t count)
{
  const dt_iop_buffer_dsc_t format = { .channels = 1, .datatype = TYPE_FLOAT };
  dt_halide_buffer_t *const plane = dt_halide_wrap(window, mask, &format);
  plane->storage = mask;
  dt_dev_drawn_t *const drawing = _drawing(piece->drawn, -id);
  dt_dev_coverage_t *const d = drawing ? drawing->value : NULL;
  if(d)
  {
    d->window = *window;
    d->count = count;
    dt_dev_pixelpipe_retain_drawn(d, plane);
  }
  return plane;
}

// pointwise folds of clipped drawings are constant, even with inversion.
// an absent group and a valid constant mask have different blend semantics
typedef struct _draw_state_t
{
  gboolean missing, uniform;
} _draw_state_t;

static dt_halide_buffer_t *_constant_plane(dt_dev_pixelpipe_iop_t *piece, const dt_iop_roi_t *roi,
                                          const float value)
{
  const dt_halide_backend_t *const backend = piece->blend_images->backend;
  dt_halide_buffer_t *const plane = dt_halide_alloc_channels(backend, roi, 1);
  if(!plane || backend->blend_fill(value, &plane->buffer)) piece->process_failed = TRUE;
  return plane;
}

static dt_halide_buffer_t *_group_plane(const dt_iop_module_t *module, dt_dev_pixelpipe_iop_t *piece,
                                        dt_masks_form_t *group, const dt_iop_roi_t *roi,
                                        _draw_state_t *state, dt_dev_drawn_t *prefix, const int depth);

static dt_halide_buffer_t *_leaf_plane(const dt_iop_module_t *module, dt_dev_pixelpipe_iop_t *piece,
                                       dt_masks_form_t *form, const dt_iop_roi_t *roi, _draw_state_t *state)
{
  const dt_halide_call_t *const images = piece->blend_images;
  if(images && (form->type & DT_MASKS_RASTER) && form->points)
  {
    state->uniform = FALSE;
    const dt_masks_point_raster_t *const ref = form->points->data;
    const dt_dev_pixelpipe_iop_t *const src =
      dt_dev_pixelpipe_raster_source(piece, ref->source, ref->instance);
    dt_halide_buffer_t *const plane = dt_dev_get_raster_mask(src, ref->id, piece);
    if(plane || piece->process_failed) return plane;

    // an unresolved member contributes zero. Omitting it would change the group
    return _constant_plane(piece, roi, 0.f);
  }
  const gboolean parametric = images && (form->type & DT_MASKS_PARAMETRIC);
  const dt_halide_backend_t *const backend = parametric ? images->backend : dt_halide_backend(NULL);
  dt_halide_buffer_t *const member = dt_halide_alloc_channels(backend, roi, 1);
  if(!member)
  {
    piece->process_failed = TRUE;
    return NULL;
  }

  if(parametric)
  {
    state->uniform = FALSE;
    if(form->points && !dt_masks_parametric_plane(piece, form, roi, member)) return member;
    if(form->points) piece->process_failed = TRUE;
  }
  else
  {
    // a shape may draw only part of its rectangle
    memset(member->storage, 0, (size_t)roi->width * roi->height * sizeof(float));
    dt_masks_extent_t extent = { 0, 0, roi->width, roi->height };
    if(dt_masks_get_mask_roi(module, piece, form, roi, member->storage, state->uniform ? &extent : NULL))
    {
      if(extent.x0 < extent.x1 && extent.y0 < extent.y1) state->uniform = FALSE;
      member->buffer.flags = halide_buffer_flag_host_dirty;
      return member;
    }
    if(form->type & DT_MASKS_PIXEL_FORMS) state->missing = TRUE;
  }
  dt_halide_free(member);
  return NULL;
}

static dt_halide_buffer_t *_drawing_window(dt_dev_pixelpipe_iop_t *piece, dt_dev_coverage_t *value,
                                           const dt_iop_roi_t *roi)
{
  dt_halide_buffer_t *const plane = value->plane;
  if(!plane) return NULL;
  const halide_dimension_t *const shape = plane->shape;
  const int x = roi->x - shape[0].min, y = roi->y - shape[1].min;
  if(x < 0 || y < 0 || x + roi->width > shape[0].extent || y + roi->height > shape[1].extent)
  {
    _release_plane(value);
    return NULL;
  }

  const dt_halide_backend_t *const backend = piece->blend_images->backend;
  if(!dt_halide_on_device(backend) && !dt_halide_host(plane))
  {
    piece->pipe->device_error = piece->process_failed = TRUE;
    return NULL;
  }
  if(roi->width == shape[0].extent && roi->height == shape[1].extent)
    return dt_halide_ref(plane);

  // a downstream blend can need a smaller window after a filter halo
  dt_halide_buffer_t *const window = dt_halide_alloc_channels(backend, roi, 1);
  if(!window || backend->copy_window(&plane->buffer, 0, 0, &window->buffer))
  {
    dt_halide_free(window);
    piece->process_failed = TRUE;
    return NULL;
  }
  return window;
}

static dt_halide_buffer_t *_render_plane(const dt_iop_module_t *module, dt_dev_pixelpipe_iop_t *piece,
                                         dt_masks_form_t *form, const dt_iop_roi_t *roi,
                                         _draw_state_t *state, dt_dev_drawn_t *d, const int depth)
{
  if(d && !d->prefix)
  {
    dt_halide_buffer_t *const plane = _drawing_window(piece, d->value, roi);
    if(plane) state->uniform = FALSE;
    if(plane || piece->process_failed) return plane;
  }
  dt_halide_buffer_t *mask = form->type & DT_MASKS_GROUP
    ? _group_plane(module, piece, form, roi, state, d && d->prefix ? d : NULL, depth)
    : _leaf_plane(module, piece, form, roi, state);
  if(!depth && mask && state->uniform)
  {
    const float value = mask->storage[0];
    dt_halide_free(mask);
    mask = _constant_plane(piece, roi, value);
  }
  if(d && !d->prefix) dt_dev_pixelpipe_retain_drawn(d->value, mask);
  return mask;
}

// consume the member and replace the accumulator. A flexi group starts
// with its first member. Classic operators always start from an empty mask
static int _fold(const dt_halide_backend_t *target, const dt_iop_roi_t *roi,
                 dt_halide_buffer_t **acc, dt_halide_buffer_t *member,
                 const dt_masks_combine_t op, const float opacity, const gboolean invert)
{
  if(op == DT_MASKS_COMBINE_REPLACE && !invert && opacity == 1.f)
  {
    dt_halide_free(*acc);
    *acc = member;
    return 0;
  }
  // a sequence of host-drawn members crosses to the device as a single plane
  const dt_halide_backend_t *const backend = member->buffer.device || (*acc && (*acc)->buffer.device)
    ? target : dt_halide_backend(NULL);
  dt_halide_buffer_t *const next = dt_halide_alloc_channels(backend, roi, 1);
  int err = halide_error_code_out_of_memory;
  if(next)
  {
    if(op == DT_MASKS_COMBINE_REPLACE)
      err = backend->blend_opacity(&member->buffer, opacity, invert, &next->buffer);
    else if(!*acc)
      err = op == DT_MASKS_COMBINE_MINIMUM || op == DT_MASKS_COMBINE_DIFFERENCE
        ? backend->blend_fill(0.f, &next->buffer)
        : backend->blend_opacity(&member->buffer, opacity, invert, &next->buffer);
    else
      err = backend->mask_combine(&(*acc)->buffer, &member->buffer, op, opacity, invert, &next->buffer);
    if(!err && next->storage) next->buffer.flags = halide_buffer_flag_host_dirty;
  }
  dt_halide_free(*acc);
  dt_halide_free(member);
  *acc = next;
  return err;
}

// outside a drawn stamp the member is zero. For these operators that leaves
// the accumulator unchanged, so only its intersection with the stamp is needed
static gboolean _zero_is_identity(const dt_masks_combine_t op)
{
  return op == DT_MASKS_COMBINE_MAXIMUM || op == DT_MASKS_COMBINE_SCREEN || op == DT_MASKS_COMBINE_SUM
    || op == DT_MASKS_COMBINE_DIFFERENCE || op == DT_MASKS_COMBINE_EXCLUSION;
}

static int _fold_stamp(dt_halide_buffer_t *acc, dt_halide_buffer_t *stamp, const dt_iop_roi_t *roi,
                       const dt_masks_extent_t *e, const dt_masks_combine_t op, const float opacity)
{
  const dt_iop_roi_t area = { roi->x + e->x0, roi->y + e->y0, e->x1 - e->x0, e->y1 - e->y0, roi->scale };
  if(!area.width || !area.height) return 0;
  const dt_halide_backend_t *const cpu = dt_halide_backend(NULL);
  dt_halide_buffer_t *const result = dt_halide_alloc_channels(cpu, &area, 1);
  if(!result) return halide_error_code_out_of_memory;
  int err = cpu->mask_combine(&acc->buffer, &stamp->buffer, op, opacity, FALSE, &result->buffer);
  if(!err)
  {
    dt_halide_buffer_t window;
    dt_halide_bind_channels(&window, &area, acc->storage + (size_t)e->y0 * roi->width + e->x0, 1);
    window.shape[1].stride = roi->width;
    err = cpu->copy_window(&result->buffer, 0, 0, &window.buffer);
    acc->buffer.flags = halide_buffer_flag_host_dirty;
  }
  dt_halide_free(result);
  return err;
}

static dt_halide_buffer_t *_group_plane(const dt_iop_module_t *module, dt_dev_pixelpipe_iop_t *piece,
                                        dt_masks_form_t *group, const dt_iop_roi_t *roi,
                                        _draw_state_t *state, dt_dev_drawn_t *prefix, const int depth)
{
  if(depth > DT_MASKS_NESTING_MAX || !group->points) return NULL;
  const dt_develop_blend_params_t *const bp = piece->blendop_data;
  const gboolean flexi = bp && (bp->mask_mode & DEVELOP_MASK_FLEXI);
  const dt_masks_point_group_t *const head = flexi ? dt_masks_group_marker(group) : NULL;
  if(flexi && (!head || (head->state & DT_MASKS_STATE_OP_BYPASS))) return NULL;

  const dt_halide_backend_t *const backend = piece->blend_images ? piece->blend_images->backend
                                                                : dt_halide_backend(NULL);
  GHashTable *const drawings = piece->blend_images ? piece->drawn : NULL;
  const int flags = head ? head->state & DT_MASKS_STATE_FLEXI_OP : 0;
  const dt_masks_combine_t combine = flags ? _operator(flags) : DT_MASKS_COMBINE_MAXIMUM;
  dt_halide_buffer_t *acc = prefix ? _drawing_window(piece, prefix->value, roi) : NULL;
  if(piece->process_failed) return NULL;
  dt_halide_buffer_t *stamp = NULL;
  gboolean active = acc != NULL;
  if(acc) state->uniform = FALSE;
  const GList *const first = acc ? prefix->resume : head ? group->points->next : group->points;
  for(const GList *l = first; ; l = l->next)
  {
    if(prefix && l == prefix->resume) dt_dev_pixelpipe_retain_drawn(prefix->value, acc);
    if(!l) break;
    const dt_masks_point_group_t *const m = l->data;
    if(m->state & (DT_MASKS_STATE_HIDDEN | DT_MASKS_STATE_DISABLE)) continue;
    dt_masks_form_t *const sel = dt_masks_get_from_id_ext(piece->pipe->forms, m->formid);
    if(!sel) continue;
    dt_dev_drawn_t *const drawing = _drawing(drawings, sel->formid);
    const gboolean refine = _refine_member(piece, m, flexi);
    if(refine) state->uniform = FALSE;
    const dt_masks_combine_t op = head ? (acc ? combine : DT_MASKS_COMBINE_REPLACE)
                                       : _operator(m->state & DT_MASKS_STATE_OP_COMBINE);
    if(acc && acc->storage && acc->refs == 1 && !acc->buffer.device && _zero_is_identity(op)
       && !drawing && !refine && !(m->state & DT_MASKS_STATE_INVERSE)
       && (sel->type & (DT_MASKS_BRUSH | DT_MASKS_PATH | DT_MASKS_CIRCLE | DT_MASKS_ELLIPSE)))
    {
      if(!stamp) stamp = dt_halide_alloc_channels(dt_halide_backend(NULL), roi, 1);
      dt_masks_extent_t extent = { 0, 0, roi->width, roi->height };
      if(stamp && !dt_masks_get_mask_roi(module, piece, sel, roi, stamp->storage, &extent)) continue;
      if(extent.x0 < extent.x1 && extent.y0 < extent.y1) state->uniform = FALSE;
      if(!stamp || _fold_stamp(acc, stamp, roi, &extent, op, m->opacity))
      {
        piece->process_failed = TRUE;
        goto discard;
      }
      active = TRUE;
      continue;
    }
    dt_halide_buffer_t *member = _render_plane(module, piece, sel, roi, state, drawing, depth + 1);
    if(piece->process_failed || state->missing)
    {
      dt_halide_free(member);
      goto discard;
    }
    if(!member) continue;

    if(refine && dt_develop_blend_refine_form_mask(piece, &member, roi, &m->refinement))
    {
      dt_halide_free(member);
      piece->process_failed = TRUE;
      goto discard;
    }

    // an unresolved raster stays empty, including when its row requests inversion
    const gboolean inverted = (m->state & DT_MASKS_STATE_INVERSE)
                              && !dt_masks_raster_is_unresolved(module, piece, sel);
    if(_fold(backend, roi, &acc, member, op, m->opacity, inverted))
    {
      piece->process_failed = TRUE;
      goto discard;
    }
    // the neutral slider of a newly added channel alone is an empty group
    active |= !flexi || !dt_masks_parametric_is_noop(sel, inverted);
  }

  if(!active) goto discard;
  if(head)
  {
    const gboolean refine = _refine_group(piece, head);
    if(refine) state->uniform = FALSE;
    if(refine && dt_develop_blend_refine_form_mask(piece, &acc, roi, &head->refinement))
    {
      piece->process_failed = TRUE;
      goto discard;
    }
    const gboolean invert = (head->state & DT_MASKS_STATE_OP_INVERT) != 0;
    dt_halide_buffer_t *const group_result = acc;
    acc = NULL;
    if(_fold(backend, roi, &acc, group_result, DT_MASKS_COMBINE_REPLACE, head->group_opacity, invert))
    {
      piece->process_failed = TRUE;
      goto discard;
    }
  }
  dt_halide_free(stamp);
  return acc;

discard:
  dt_halide_free(stamp);
  dt_halide_free(acc);
  return NULL;
}

dt_halide_buffer_t *dt_masks_group_render_roi(dt_iop_module_t *module, dt_dev_pixelpipe_iop_t *piece,
                                              dt_masks_form_t *form, const dt_iop_roi_t *roi,
                                              gboolean *pixels_missing)
{
  _draw_state_t state = { .uniform = piece->blend_images && dt_halide_on_device(piece->blend_images->backend) };
  dt_dev_drawn_t *const drawing = _drawing(piece->drawn, form->formid);
  dt_halide_buffer_t *const plane = _render_plane(module, piece, form, roi, &state, drawing, 0);
  *pixels_missing = state.missing;
  return plane;
}

static GSList *_group_setup_mouse_actions(const dt_masks_form_t *const form)
{
  GSList *lm = NULL;
  // initialize the mask of seen shapes to the set of flags which
  // aren't actually shapes
  dt_masks_type_t seen_types = (DT_MASKS_GROUP | DT_MASKS_CLONE | DT_MASKS_NON_CLONE);
  // iterate over the shapes in the group, adding the mouse_action for
  // each distinct type of shape

  for(GList *fpts = form->points; fpts; fpts = g_list_next(fpts))
  {
    dt_masks_point_group_t *fpt = fpts->data;
    dt_masks_form_t *sel = dt_masks_get_from_id(darktable.develop, fpt->formid);
    if(!sel || (sel->type & ~seen_types) == 0)
      continue;
    if(sel->functions && sel->functions->setup_mouse_actions)
    {
      GSList *new_actions = sel->functions->setup_mouse_actions(sel);
      lm = g_slist_concat(lm, new_actions);
      seen_types |= sel->type;
    }
  }
  return lm;
}

static void _group_duplicate_points(dt_develop_t *const dev,
                                    dt_masks_form_t *const base,
                                    dt_masks_form_t *const dest)
{
  for(GList *pts = base->points; pts; pts = g_list_next(pts))
  {
    dt_masks_point_group_t *pt = pts->data;
    if(dt_masks_point_is_marker(pt))
    {
      dt_masks_group_copy_marker(dev->forms, dest, pt);
      continue;
    }
    dt_masks_point_group_t *npt = calloc(1, sizeof(dt_masks_point_group_t));

    npt->formid = dt_masks_form_duplicate(dev, pt->formid);
    npt->parentid = dest->formid;
    npt->state = pt->state;
    npt->opacity = pt->opacity;
    npt->refinement = pt->refinement;
    npt->group_opacity = pt->group_opacity;
    dest->points = g_list_append(dest->points, npt);
  }
}

// a group renders a member group by recursing through the functions table,
// which has no room for a depth, so a cyclic tree would recurse until the
// stack is gone. Pipes render on threads of their own, hence the per-thread
// count
static __thread int _render_depth = 0;

static int _group_get_mask_guarded(const dt_iop_module_t *const module,
                                   const dt_dev_pixelpipe_iop_t *const piece,
                                   dt_masks_form_t *const form,
                                   float **buffer,
                                   int *width,
                                   int *height,
                                   int *posx,
                                   int *posy)
{
  if(_render_depth > DT_MASKS_NESTING_MAX) return 0;
  _render_depth++;
  const int ok = _group_get_mask(module, piece, form, buffer, width, height, posx, posy);
  _render_depth--;
  return ok;
}

static int _group_get_mask_roi(const dt_iop_module_t *const restrict module,
                                       const dt_dev_pixelpipe_iop_t *const restrict piece,
                                       dt_masks_form_t *const form,
                                       const dt_iop_roi_t *const roi,
                                       float *const restrict buffer,
                                       dt_masks_extent_t *const extent)
{
  dt_dev_pixelpipe_iop_t *const pc = (dt_dev_pixelpipe_iop_t *)piece;
  _draw_state_t state = { 0 };
  dt_halide_buffer_t *const mask = _group_plane(module, pc, form, roi, &state, NULL, 0);
  if(!mask)
  {
    const dt_develop_blend_params_t *const bp = piece->blendop_data;
    const gboolean opaque = !state.missing && bp && (bp->mask_mode & DEVELOP_MASK_FLEXI);
    dt_iop_image_fill(buffer, opaque ? 1.f : 0.f, roi->width, roi->height, 1);
    return 0;
  }
  if(mask->storage) dt_iop_image_copy_by_size(buffer, mask->storage, roi->width, roi->height, 1);
  else if(dt_halide_download(mask, buffer)) pc->process_failed = TRUE;
  dt_halide_free(mask);
  return !piece->process_failed;
}

// The function table for groups.  This must be public, i.e. no "static" keyword.
const dt_masks_functions_t dt_masks_functions_group = {
  .point_struct_size = sizeof(struct dt_masks_point_group_t),
  .sanitize_config = NULL,
  .setup_mouse_actions = _group_setup_mouse_actions,
  .set_form_name = NULL,
  .set_hint_message = NULL,
  .duplicate_points = _group_duplicate_points,
  .initial_source_pos = NULL,
  .get_distance = NULL,
  .get_points = NULL,
  .get_points_border = NULL,
  .get_mask = _group_get_mask_guarded,
  .get_mask_roi = _group_get_mask_roi,
  .get_area = NULL,
  .get_source_area = NULL,
  .mouse_moved = _group_events_mouse_moved,
  .mouse_scrolled = _group_events_mouse_scrolled,
  .button_pressed = _group_events_button_pressed,
  .button_released = _group_events_button_released,
//TODO:  .post_expose = _group_events_post_expose
};


// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
