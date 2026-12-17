/*
    This file is part of darktable,
    Copyright (C) 2011-2026 darktable developers.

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

#include "control/conf.h"
#include "control/control.h"
#include "common/gdk_event_utils.h"
#include "develop/blend.h"
#include "develop/imageop.h"
#include "develop/imageop_gui.h"
#include "develop/masks.h"
#include "gui/accelerators.h"
#include "gui/gtk.h"
#include "halide/kernels.h"
#include "iop/iop_api.h"

#include <gtk/gtk.h>
#include <stdlib.h>


// this is the version of the modules parameters,
// and includes version information about compile-time dt
DT_MODULE_INTROSPECTION(2, dt_iop_spots_params_t)

typedef struct dt_iop_spots_params_t
{
  int clone_id[64];
  int clone_algo[64];
} dt_iop_spots_params_t;

typedef struct dt_iop_spots_gui_data_t
{
  GtkLabel *label;
  GtkWidget *bt_path, *bt_circle, *bt_ellipse, *bt_edit_masks;
} dt_iop_spots_gui_data_t;

typedef struct dt_iop_spots_params_t dt_iop_spots_data_t;


// this returns a translatable name
const char *name()
{
  return _("spot removal");
}

const char *deprecated_msg()
{
  return _("this module is deprecated. please use the retouch module instead.");
}

const char **description(dt_iop_module_t *self)
{
  return dt_iop_set_description(self, _("remove sensor dust spots"),
                                      _("corrective"),
                                      _("linear, RGB, scene-referred"),
                                      _("geometric, raw"),
                                      _("linear, RGB, scene-referred"));
}

int default_group()
{
  return IOP_GROUP_CORRECT | IOP_GROUP_EFFECTS;
}

int flags()
{
  return IOP_FLAGS_SUPPORTS_BLENDING | IOP_FLAGS_NO_MASKS | IOP_FLAGS_DEPRECATED;
}

dt_iop_colorspace_type_t default_colorspace(dt_iop_module_t *self,
                                            dt_dev_pixelpipe_t *pipe,
                                            dt_dev_pixelpipe_iop_t *piece)
{
  return IOP_CS_RGB;
}

int legacy_params(dt_iop_module_t *self,
                  const void *const old_params,
                  const int old_version,
                  void **new_params,
                  int32_t *new_params_size,
                  int *new_version)
{
  typedef struct dt_iop_spots_params_v2_t
  {
    int clone_id[64];
    int clone_algo[64];
  } dt_iop_spots_params_v2_t;

  if(old_version == 1)
  {
    typedef struct dt_iop_spots_v1_t
    {
      float x, y;
      float xc, yc;
      float radius;
    } dt_iop_spots_v1_t;
    typedef struct dt_iop_spots_params_v1_t
    {
      int num_spots;
      dt_iop_spots_v1_t spot[32];
    } dt_iop_spots_params_v1_t;

    const dt_iop_spots_params_v1_t *o = (dt_iop_spots_params_v1_t *)old_params;
    dt_iop_spots_params_v2_t *n = malloc(sizeof(dt_iop_spots_params_v2_t));

    memset(n, 0, sizeof(dt_iop_spots_params_v2_t));

    for(int i = 0; i < o->num_spots; i++)
    {
      // we have to register a new circle mask
      dt_masks_form_t *form = dt_masks_create(DT_MASKS_CIRCLE | DT_MASKS_CLONE);

      // spots v1 was before raw orientation changes
      form->version = 1;

      dt_masks_point_circle_t *circle = (malloc(sizeof(dt_masks_point_circle_t)));
      circle->center[0] = o->spot[i].x;
      circle->center[1] = o->spot[i].y;
      circle->radius = o->spot[i].radius;
      circle->border = 0.0f;
      form->points = g_list_append(form->points, circle);
      form->source[0] = o->spot[i].xc;
      form->source[1] = o->spot[i].yc;

      // adapt for raw orientation changes
      dt_masks_legacy_params(self->dev, form, form->version, dt_masks_version());

      dt_masks_gui_form_save_creation(self->dev, self, form, NULL);

      // and add it to the module params
      n->clone_id[i] = form->formid;
      n->clone_algo[i] = 2;
    }

    // look for spot history num, if not found then it will be added
    // at the end of the list.
    int last_spot_num = 0;
    int count = 0;
    for(GList *l = self->dev->history; l; l = g_list_next(l))
    {
      dt_dev_history_item_t *item = l->data;
      count++;
      if(!strcmp(item->op_name, "spots")) last_spot_num = item->num;
    }

    if(last_spot_num == 0) last_spot_num = count;

    // record all forms for this module & history num
    // also record the group in the blend params.

    dt_develop_blend_params_t *bp = self->blend_params;

    for(GList *l = self->dev->forms; l; l = g_list_next(l))
    {
      dt_masks_form_t *form = l->data;
      if(form && (form->type & DT_MASKS_GROUP))
        bp->mask_id = form->formid;
      if(form)
        dt_masks_write_masks_history_item(self->dev->image_storage.id, last_spot_num, form);
    }

    *new_params = n;
    *new_params_size = sizeof(dt_iop_spots_params_v2_t);
    *new_version = 2;
    return 0;
  }
  return 1;
}

static void _resynch_params(dt_iop_module_t *self)
{
  dt_iop_spots_params_t *p = self->params;
  dt_develop_blend_params_t *bp = self->blend_params;

  // we create 2 new buffers
  int nid[64] = { 0 };
  int nalgo[64] = { 2 };

  // we go through all forms in blend params
  dt_masks_form_t *grp = dt_masks_get_from_id(darktable.develop, bp->mask_id);
  if(grp && (grp->type & DT_MASKS_GROUP))
  {
    int i = 0;
    for(GList *forms = grp->points; (i < 64) && forms; forms = g_list_next(forms))
    {
      dt_masks_point_group_t *grpt = forms->data;
      nid[i] = grpt->formid;
      for(int j = 0; j < 64; j++)
      {
        if(p->clone_id[j] == nid[i])
        {
          nalgo[i] = p->clone_algo[j];
          break;
        }
      }
      i++;
    }
  }

  // we reaffect params
  for(int i = 0; i < 64; i++)
  {
    p->clone_algo[i] = nalgo[i];
    p->clone_id[i] = nid[i];
  }
}

static gboolean _reset_form_creation(GtkWidget *widget, dt_iop_module_t *self)
{
  dt_iop_spots_gui_data_t *g = self->gui_data;

  // we check the nb of shapes limit
  dt_masks_form_t *grp = dt_masks_get_from_id(self->dev, self->blend_params->mask_id);
  guint nb = 0;
  if(grp && (grp->type & DT_MASKS_GROUP)) nb = g_list_length(grp->points);

  if(nb >= 64)
  {
    dt_control_log(_("spot module is limited to 64 shapes. please add a new instance!"));
  }

  if(nb < 64
     && (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(g->bt_path))
         || gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(g->bt_circle))
         || gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(g->bt_ellipse))))
  {
    // we unset the creation mode
    dt_masks_change_form_gui(NULL);
  }
  if(widget != g->bt_path || nb >= 64)
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_path), FALSE);
  if(widget != g->bt_circle || nb >= 64)
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_circle), FALSE);
  if(widget != g->bt_ellipse || nb >= 64)
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_ellipse), FALSE);

  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_edit_masks), FALSE);

  return (nb < 64);
}

static int _shape_is_being_added(dt_iop_module_t *self, const int shape_type)
{
  int being_added = 0;

  if(self->dev->form_gui && self->dev->form_visible
     && ((self->dev->form_gui->creation
          && self->dev->form_gui->creation_module == self)
         || (self->dev->form_gui->creation_continuous
             && self->dev->form_gui->creation_continuous_module == self)))
  {
    if(self->dev->form_visible->type & DT_MASKS_GROUP)
    {
      GList *forms = self->dev->form_visible->points;
      if(forms)
      {
        dt_masks_point_group_t *grpt = forms->data;
        if(grpt)
        {
          const dt_masks_form_t *form =
            dt_masks_get_from_id(darktable.develop, grpt->formid);
          if(form) being_added = (form->type & shape_type);
        }
      }
    }
    else
      being_added = (self->dev->form_visible->type & shape_type);
  }
  return being_added;
}

static gboolean _add_shape(GtkWidget *widget,
                           const int creation_continuous,
                           dt_iop_module_t *self)
{
  //turn module on (else shape creation won't work)
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(self->off), TRUE);

  //switch mask edit mode off
  dt_iop_gui_blend_data_t *bd = self->blend_data;
  if(bd) bd->masks_shown = DT_MASKS_EDIT_OFF;

  if(!_reset_form_creation(widget, self)) return TRUE;
  if(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(widget))) return FALSE;

  dt_iop_spots_gui_data_t *g = self->gui_data;
  // we want to be sure that the iop has focus
  dt_iop_request_focus(self);
  // we create the new form
  dt_masks_type_t type = DT_MASKS_CIRCLE;
  if(widget == g->bt_path)
    type = DT_MASKS_PATH;
  else if(widget == g->bt_circle)
    type = DT_MASKS_CIRCLE;
  else if(widget == g->bt_ellipse)
    type = DT_MASKS_ELLIPSE;


  dt_masks_form_t *form = dt_masks_create(type | DT_MASKS_CLONE);
  dt_masks_change_form_gui(form);
  darktable.develop->form_gui->creation_module = self;

  if(creation_continuous)
  {
    darktable.develop->form_gui->creation_continuous = TRUE;
    darktable.develop->form_gui->creation_continuous_module = self;
  }
  else
  {
    darktable.develop->form_gui->creation_continuous = FALSE;
    darktable.develop->form_gui->creation_continuous_module = NULL;
  }

  dt_control_queue_redraw_center();
  return FALSE;
}

static void _add_shape_callback(GtkGestureSingle *gesture,
                                 int n_press,
                                 double x,
                                 double y,
                                 dt_iop_module_t *self)
{
  if(dt_atomic_get_int(&darktable.gui->reset) != 0) return;

  GtkWidget *widget = dt_gui_get_widget(gesture);
  const dt_iop_spots_gui_data_t *g = self->gui_data;

  const gboolean creation_continuous =
    dt_modifier_is(dt_gui_current_state(gesture), GDK_CONTROL_MASK);

  _add_shape(widget, creation_continuous, self);

  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_circle),
                               _shape_is_being_added(self, DT_MASKS_CIRCLE));
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_ellipse),
                               _shape_is_being_added(self, DT_MASKS_ELLIPSE));
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_path),
                               _shape_is_being_added(self, DT_MASKS_PATH));
}

static void _edit_masks(GtkGestureSingle *gesture,
                          int n_press,
                          double x,
                          double y,
                          dt_iop_module_t *self)
{
  if(dt_atomic_get_int(&darktable.gui->reset) != 0) return;

  // if we don't have the focus, request for it and quit, gui_focus() do the rest
  if(darktable.develop->gui_module != self)
  {
    dt_iop_request_focus(self);
    return;
  }

  dt_iop_gui_blend_data_t *bd = self->blend_data;
  dt_iop_spots_gui_data_t *g = self->gui_data;

  //hide all shapes and free if some are in creation
  if(darktable.develop->form_gui->creation
     && darktable.develop->form_gui->creation_module == self)
    dt_masks_change_form_gui(NULL);

  if(darktable.develop->form_gui->creation_continuous_module == self)
  {
    darktable.develop->form_gui->creation_continuous = FALSE;
    darktable.develop->form_gui->creation_continuous_module = NULL;
  }

  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_path), FALSE);
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_circle), FALSE);
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_ellipse), FALSE);

  DT_ENTER_GUI_UPDATE();

  dt_iop_color_picker_reset(self, TRUE);

  dt_masks_set_edit_mode(self,
                         self->dev->form_gui->edit_mode == DT_MASKS_EDIT_FULL
                         ? DT_MASKS_EDIT_OFF
                         : DT_MASKS_EDIT_FULL);

  // update edit shapes status
  dt_develop_blend_params_t *bp = self->blend_params;
  dt_masks_form_t *grp = dt_masks_get_from_id(darktable.develop, bp->mask_id);
  //only toggle shape show button if shapes exist
  if(grp && (grp->type & DT_MASKS_GROUP) && grp->points)
  {
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_edit_masks),
                                 (bd->masks_shown != DT_MASKS_EDIT_OFF)
                                 && (darktable.develop->gui_module == self));
  }
  else
  {
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_edit_masks), FALSE);
  }

  DT_LEAVE_GUI_UPDATE();

  dt_control_queue_redraw_center();
}

typedef struct dt_spot_t
{
  dt_masks_form_t *form;
  GdkRectangle area;
  int dx, dy, x0, y0, radius;
  float opacity;
} dt_spot_t;

// clip in destination coordinates, preserving the mask origin for partial windows
static int _spots(const dt_dev_pixelpipe_iop_t *piece, const float scale,
                  const GdkRectangle *in, const GdkRectangle *out, dt_spot_t spots[64])
{
  const dt_iop_spots_data_t *const d = piece->data;
  const dt_develop_blend_params_t *const bp = piece->blendop_data;
  const dt_masks_form_t *const group = dt_masks_get_from_id_ext(piece->pipe->forms, bp->mask_id);
  if(!group || !(group->type & DT_MASKS_GROUP)) return 0;

  const float sx = piece->pipe->iwidth * scale, sy = piece->pipe->iheight * scale;
  int count = 0, pos = 0;
  for(const GList *it = group->points; it && pos < 64; it = it->next, pos++)
  {
    const dt_masks_point_group_t *const point = it->data;
    dt_masks_form_t *const form = dt_masks_get_from_id_ext(piece->pipe->forms, point->formid);
    if(!form) continue;

    const float *target;
    if(form->type & DT_MASKS_PATH)
      target = ((const dt_masks_point_path_t *)form->points->data)->corner;
    else if(form->type & DT_MASKS_CIRCLE)
      target = ((const dt_masks_point_circle_t *)form->points->data)->center;
    else if(form->type & DT_MASKS_ELLIPSE)
      target = ((const dt_masks_point_ellipse_t *)form->points->data)->center;
    else
      continue;

    dt_boundingbox_t points DT_ALIGNED_ARRAY = {
      target[0] * sx, target[1] * sy, form->source[0] * sx, form->source[1] * sy
    };
    if(!dt_dev_pixelpipe_transform(piece->pipe, FALSE, piece->iop_order,
                                   DT_DEV_TRANSFORM_DIR_BACK_INCL, points, 2)) continue;

    dt_spot_t spot = { .form = form, .opacity = point->opacity };
    GdkRectangle extent;
    if(d->clone_algo[pos] == 1 && (form->type & DT_MASKS_CIRCLE))
    {
      // legacy circles truncate the two corners separately and ignore group opacity
      const dt_masks_point_circle_t *const circle = form->points->data;
      const int radius = circle->radius * MIN(sx, sy);
      if(!radius) continue;
      spot.radius = radius;
      spot.x0 = points[0] - radius;
      spot.y0 = points[1] - radius;
      spot.dx = spot.x0 - (int)(points[2] - radius);
      spot.dy = spot.y0 - (int)(points[3] - radius);
      extent = (GdkRectangle){ spot.x0, spot.y0, 2 * radius, 2 * radius };
    }
    else
    {
      spot.dx = points[0] - points[2];
      spot.dy = points[1] - points[3];
      if(!spot.dx && !spot.dy) continue;
      int x, y, w, h;
      if(!dt_masks_get_area(piece->module, piece, form, &w, &h, &x, &y)) continue;
      spot.x0 = x * scale;
      spot.y0 = y * scale;
      // the outermost row and column on each side are excluded after scaling
      extent = (GdkRectangle){ spot.x0 + 1, spot.y0 + 1, (int)(w * scale) - 2, (int)(h * scale) - 2 };
    }

    const GdkRectangle available = { in->x + spot.dx, in->y + spot.dy, in->width, in->height };
    if(gdk_rectangle_intersect(&extent, out, &spot.area)
       && gdk_rectangle_intersect(&spot.area, &available, &spot.area))
      spots[count++] = spot;
  }
  return count;
}

void modify_roi_in(dt_iop_module_t *self, dt_dev_pixelpipe_iop_t *piece,
                   const dt_iop_roi_t *out, dt_iop_roi_t *in)
{
  // a donor can lie outside a downstream crop
  const GdkRectangle image = { 0, 0, ceilf(piece->buf_in.width * out->scale),
                                ceilf(piece->buf_in.height * out->scale) };
  GdkRectangle required = { out->x, out->y, out->width, out->height };
  dt_spot_t spots[64];
  const int count = _spots(piece, out->scale, &image, &required, spots);
  for(int i = 0; i < count; i++)
  {
    GdkRectangle donor = spots[i].area;
    donor.x -= spots[i].dx;
    donor.y -= spots[i].dy;
    gdk_rectangle_union(&required, &donor, &required);
  }
  *in = (dt_iop_roi_t){ required.x, required.y, required.width, required.height, out->scale };
}

int process_halide(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  int err = call->backend->copy_window(call->input, 0, 0, call->output);
  if(err) return err;

  const halide_dimension_t *const src = call->input->dim, *const dst = call->output->dim;
  const GdkRectangle in = { src[0].min, src[1].min, src[0].extent, src[1].extent };
  const GdkRectangle out = { dst[0].min, dst[1].min, dst[0].extent, dst[1].extent };
  const float scale = piece->processed_roi_out.scale;
  dt_spot_t spots[64];
  const int count = _spots(piece, scale, &in, &out, spots);
  for(int i = 0; i < count; i++)
  {
    if(dt_dev_piece_shutdown(piece, TRUE)) return halide_error_code_generic_error;
    const dt_spot_t *const s = spots + i;
    const GdkRectangle a = s->area;
    if(s->radius)
      err = call->backend->spots_circle(call->input, a.x, a.y, a.width, a.height,
                                         s->dx, s->dy, s->x0, s->y0, s->radius, call->output);
    else
    {
      dt_halide_buffer_t *coverage = dt_masks_get_repair(piece, s->form->formid, NULL, NULL);
      if(!coverage)
      {
        float *mask = NULL;
        int x, y, w, h;
        if(!dt_masks_get_mask(piece->module, piece, s->form, &mask, &w, &h, &x, &y))
          return halide_error_code_generic_error;
        const dt_iop_roi_t bounds = { 0, 0, w, h, 1.f };
        coverage = dt_masks_bind_repair(piece, s->form->formid, &bounds, mask, 0);
      }
      err = call->backend->spots_drawn(call->input, a.x, a.y, a.width, a.height,
                                        s->dx, s->dy, s->x0, s->y0, &coverage->buffer,
                                        scale, s->opacity, call->output);
      dt_halide_free(coverage);
    }
    if(err) return err;
  }
  return 0;
}

void distort_mask(dt_iop_module_t *self,
                  dt_dev_pixelpipe_iop_t *piece,
                  const float *const in,
                  float *const out,
                  const dt_iop_roi_t *const roi_in,
                  const dt_iop_roi_t *const roi_out)
{
  dt_iop_process_halide_mask(piece, in, out, roi_in, roi_out);
}

/** init, cleanup, commit to pipeline */
void init(dt_iop_module_t *self)
{
  // we don't need global data:
  self->global_data = NULL; // malloc(sizeof(dt_iop_spots_global_data_t));
  self->params = calloc(1, sizeof(dt_iop_spots_params_t));
  self->default_params = calloc(1, sizeof(dt_iop_spots_params_t));
  // our module is disabled by default
  // by default:
  self->default_enabled = FALSE;
  self->params_size = sizeof(dt_iop_spots_params_t);
  self->gui_data = NULL;
  // init defaults:
  dt_iop_spots_params_t tmp = (dt_iop_spots_params_t){ { 0 }, { 2 } };

  memcpy(self->default_params, &tmp, sizeof(dt_iop_spots_params_t));
}

void gui_focus(dt_iop_module_t *self, gboolean in)
{
  if(self->enabled && !darktable.develop->full.pipe->loading)
  {
    dt_iop_spots_gui_data_t *g = self->gui_data;

    if(in)
    {
      dt_iop_gui_blend_data_t *bd = self->blend_data;

      // update edit shapes status
      dt_develop_blend_params_t *bp = self->blend_params;
      dt_masks_form_t *grp = dt_masks_get_from_id(darktable.develop, bp->mask_id);
      //only toggle shape show button if shapes exist
      if(grp && (grp->type & DT_MASKS_GROUP) && grp->points)
      {
        if(bd->masks_shown == DT_MASKS_EDIT_OFF)
          dt_masks_set_edit_mode(self, DT_MASKS_EDIT_FULL);

        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_edit_masks),
                                     (bd->masks_shown != DT_MASKS_EDIT_OFF)
                                     && (darktable.develop->gui_module == self));
      }
      else
      {
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_edit_masks), FALSE);
      }
    }
    else
    {
      // lost focus, hide all shapes
      if(darktable.develop->form_gui->creation
         && darktable.develop->form_gui->creation_module == self)
        dt_masks_change_form_gui(NULL);

      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_path), FALSE);
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_circle), FALSE);
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_ellipse), FALSE);
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_edit_masks), FALSE);
      dt_masks_set_edit_mode(self, DT_MASKS_EDIT_OFF);
    }
  }
}

void init_pipe(dt_iop_module_t *self,
               dt_dev_pixelpipe_t *pipe,
               dt_dev_pixelpipe_iop_t *piece)
{
  piece->data = malloc(sizeof(dt_iop_spots_data_t));
  piece->region = DT_DEV_REGION_WINDOW;
}

void cleanup_pipe(dt_iop_module_t *self,
                  dt_dev_pixelpipe_t *pipe,
                  dt_dev_pixelpipe_iop_t *piece)
{
  free(piece->data);
  piece->data = NULL;
}

/** gui callbacks, these are needed. */
void gui_update(dt_iop_module_t *self)
{
  _resynch_params(self);
  dt_iop_spots_gui_data_t *g = self->gui_data;
  // update clones count
  dt_masks_form_t *grp = dt_masks_get_from_id(self->dev, self->blend_params->mask_id);
  guint nb = 0;
  if(grp && (grp->type & DT_MASKS_GROUP)) nb = g_list_length(grp->points);
  gchar *str = g_strdup_printf("%u", nb);
  gtk_label_set_text(g->label, str);
  g_free(str);

  // enable/disable shapes toolbar
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_circle),
                               _shape_is_being_added(self, DT_MASKS_CIRCLE));
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_path),
                               _shape_is_being_added(self, DT_MASKS_PATH));
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_ellipse),
                               _shape_is_being_added(self, DT_MASKS_ELLIPSE));

  // update edit shapes status
  dt_iop_gui_blend_data_t *bd = self->blend_data;

  if(darktable.develop->history_updating) bd->masks_shown = DT_MASKS_EDIT_OFF;

  //only toggle shape show button if shapes exist
  if(grp && (grp->type & DT_MASKS_GROUP) && grp->points)
  {
    gtk_toggle_button_set_active
      (GTK_TOGGLE_BUTTON(g->bt_edit_masks),
       (bd->masks_shown != DT_MASKS_EDIT_OFF) && (darktable.develop->gui_module == self));
  }
  else
  {
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_edit_masks), FALSE);
  }
  dt_control_queue_redraw_center();
}

void gui_init(dt_iop_module_t *self)
{
  dt_iop_spots_gui_data_t *g = IOP_GUI_ALLOC(spots);

  g->label = GTK_LABEL(dt_ui_label_new("-1"));
  self->widget = dt_gui_hbox(dt_ui_label_new(_("number of strokes:")), g->label);

  gtk_widget_set_tooltip_text(self->widget,
                              _("click on a shape and drag on canvas.\nuse the mouse wheel "
                                "to adjust size.\nright-click to remove a shape."));

  g->bt_edit_masks = dt_iop_togglebutton_new(self, NULL, N_("show and edit shapes"), NULL,
                                             G_CALLBACK(_edit_masks), TRUE, 0, 0,
                                             dtgtk_cairo_paint_masks_eye, self->widget);

  g->bt_path = dt_iop_togglebutton_new(self, N_("shapes"),
                                       N_("add path"), N_("add multiple paths"),
                                       G_CALLBACK(_add_shape_callback), TRUE, 0, 0,
                                       dtgtk_cairo_paint_masks_path, self->widget);

  g->bt_ellipse = dt_iop_togglebutton_new(self, N_("shapes"),
                                          N_("add ellipse"), N_("add multiple ellipses"),
                                          G_CALLBACK(_add_shape_callback), TRUE, 0, 0,
                                          dtgtk_cairo_paint_masks_ellipse, self->widget);

  g->bt_circle = dt_iop_togglebutton_new(self, N_("shapes"),
                                         N_("add circle"), N_("add multiple circles"),
                                         G_CALLBACK(_add_shape_callback), TRUE, 0, 0,
                                         dtgtk_cairo_paint_masks_circle, self->widget);
}

void gui_reset(dt_iop_module_t *self)
{
  // hide the previous masks
  dt_masks_reset_form_gui();
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
