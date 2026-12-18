/*
    This file is part of darktable,
    Copyright (C) 2017-2026 darktable developers.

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
#include "common/gdk_event_utils.h"

#include "bauhaus/bauhaus.h"
#include "common/bilateral.h"
#include "common/colorspaces_inline_conversions.h"
#include "common/imagebuf.h"
#include "develop/develop.h"
#include "develop/imageop.h"
#include "develop/blend.h"
#include "develop/imageop_math.h"
#include "develop/imageop_gui.h"
#include "develop/masks.h"
#include "halide/filters.h"
#include "halide/trc.h"
#include "iop/iop_api.h"
#include "dtgtk/drawingarea.h"
#include "gui/accelerators.h"
#include "gui/color_picker_proxy.h"
#include <stdlib.h>

// this is the version of the modules parameters,
// and includes version information about compile-time dt
DT_MODULE_INTROSPECTION(3, dt_iop_retouch_params_t)

#define RETOUCH_NO_FORMS 300
#define RETOUCH_MAX_SCALES 15
#define RETOUCH_NO_SCALES (RETOUCH_MAX_SCALES + 2)

#define RETOUCH_PREVIEW_LVL_MIN -3.0f
#define RETOUCH_PREVIEW_LVL_MAX 3.0f

typedef enum dt_iop_retouch_drag_types_t {
  DT_IOP_RETOUCH_WDBAR_DRAG_TOP = 1,
  DT_IOP_RETOUCH_WDBAR_DRAG_BOTTOM = 2,
} dt_iop_retouch_drag_types_t;

typedef enum dt_iop_retouch_fill_modes_t {
  DT_IOP_RETOUCH_FILL_ERASE = 0, // $DESCRIPTION: "erase"
  DT_IOP_RETOUCH_FILL_COLOR = 1  // $DESCRIPTION: "color"
} dt_iop_retouch_fill_modes_t;

typedef enum dt_iop_retouch_blur_types_t {
  DT_IOP_RETOUCH_BLUR_GAUSSIAN = 0, // $DESCRIPTION: "gaussian"
  DT_IOP_RETOUCH_BLUR_BILATERAL = 1 // $DESCRIPTION: "bilateral"
} dt_iop_retouch_blur_types_t;

typedef enum dt_iop_retouch_algo_type_t {
  DT_IOP_RETOUCH_NONE = 0,  // $DESCRIPTION: "unused"
  DT_IOP_RETOUCH_CLONE = 1, // $DESCRIPTION: "clone"
  DT_IOP_RETOUCH_HEAL = 2,  // $DESCRIPTION: "heal"
  DT_IOP_RETOUCH_BLUR = 3,  // $DESCRIPTION: "blur"
  DT_IOP_RETOUCH_FILL = 4   // $DESCRIPTION: "fill"
} dt_iop_retouch_algo_type_t;

typedef struct dt_iop_retouch_form_data_t
{
  dt_mask_id_t formid; // from masks, form->formid
  int scale;  // 0==original image; 1..RETOUCH_MAX_SCALES==scale; RETOUCH_MAX_SCALES+1==residual
  dt_iop_retouch_algo_type_t algorithm;  // clone, heal, blur, fill

  dt_iop_retouch_blur_types_t blur_type; // gaussian, bilateral
  float blur_radius;                     // radius for blur algorithm

  dt_iop_retouch_fill_modes_t fill_mode; // mode for fill algorithm, erase or fill with color
  float fill_color[3];                   // color for fill algorithm
  float fill_brightness;                 // value to be added to the color
  int distort_mode; // module v1 => 1, otherwise 2. mode 1 as issues if there's distortion before this module
} dt_iop_retouch_form_data_t;

enum
{
  RT_DISPLAY_SCALE = 1 << 0,
  RT_DISPLAY_MASK = 1 << 1,
  RT_SUPPRESS = 1 << 2,
  RT_AUTO_LEVELS = 1 << 3
};

typedef struct dt_iop_retouch_result_t
{
  int first_scale_visible;
  int scales;
  int auto_scale;
  float levels[3];
} dt_iop_retouch_result_t;

typedef struct dt_iop_retouch_params_t
{
  dt_iop_retouch_form_data_t rt_forms[RETOUCH_NO_FORMS]; // array of masks index and additional data

  dt_iop_retouch_algo_type_t algorithm; // $DEFAULT: DT_IOP_RETOUCH_HEAL clone, heal, blur, fill

  int num_scales;       // $DEFAULT: 0 number of wavelets scales
  int curr_scale;       // $DEFAULT: 0 current wavelet scale
  int merge_from_scale; // $DEFAULT: 0

  float preview_levels[3];

  dt_iop_retouch_blur_types_t blur_type; // $DEFAULT: DT_IOP_RETOUCH_BLUR_GAUSSIAN $DESCRIPTION: "blur type" gaussian, bilateral
  float blur_radius; // $MIN: 0.1 $MAX: 200.0 $DEFAULT: 10.0 $DESCRIPTION: "blur radius" radius for blur algorithm

  dt_iop_retouch_fill_modes_t fill_mode; // $DEFAULT: DT_IOP_RETOUCH_FILL_ERASE $DESCRIPTION: "fill mode" mode for fill algorithm, erase or fill with color
  float fill_color[3];   // $DEFAULT: 0.0 color for fill algorithm
  float fill_brightness; // $MIN: -1.0 $MAX: 1.0 $DESCRIPTION: "brightness" value to be added to the color
  int max_heal_iter;     // $DEFAULT: 2000 $DESCRIPTION: "max_iter" number of iterations for heal algorithm
} dt_iop_retouch_params_t;

typedef struct dt_iop_retouch_gui_data_t
{
  int copied_scale; // scale to be copied to another scale
  gboolean levels_initialized;

  GtkLabel *label_form;                                                   // display number of forms
  GtkLabel *label_form_selected;                                          // display number of forms selected
  GtkWidget *bt_edit_masks, *bt_path, *bt_circle, *bt_ellipse, *bt_brush; // shapes
  GtkWidget *bt_clone, *bt_heal, *bt_blur, *bt_fill;                      // algorithms
  GtkWidget *bt_showmask, *bt_suppress;                                   // suppress & show masks

  GtkWidget *wd_bar; // wavelet decompose bar
  GtkLabel *lbl_num_scales;
  GtkLabel *lbl_curr_scale;
  GtkLabel *lbl_merge_from_scale;
  float wdbar_mouse_x, wdbar_mouse_y;
  int curr_scale; // scale box under mouse
  gboolean is_dragging;
  gboolean upper_cursor; // mouse on merge from scale cursor
  gboolean lower_cursor; // mouse on num scales cursor
  gboolean upper_margin; // mouse on the upper band
  gboolean lower_margin; // mouse on the lower band

  GtkWidget *bt_display_wavelet_scale; // show decomposed scale

  GtkWidget *bt_copy_scale; // copy all shapes from one scale to another
  GtkWidget *bt_paste_scale;

  GtkWidget *vbox_preview_scale;

  GtkDarktableGradientSlider *preview_levels_gslider;

  GtkWidget *bt_auto_levels;

  GtkWidget *vbox_blur;
  GtkWidget *cmb_blur_type;
  GtkWidget *sl_blur_radius;

  GtkWidget *vbox_fill;
  GtkWidget *hbox_color_pick;
  GtkWidget *colorpick;   // select a specific color
  GtkWidget *colorpicker; // pick a color from the picture

  GtkWidget *cmb_fill_mode;
  GtkWidget *sl_fill_brightness;

  GtkWidget *sl_mask_opacity; // draw mask opacity
} dt_iop_retouch_gui_data_t;

typedef struct dt_iop_retouch_data_t
{
  dt_iop_retouch_params_t params;
  dt_iop_retouch_result_t result;
} dt_iop_retouch_data_t;

// this returns a translatable name
const char *name()
{
  return _("retouch");
}

const char *aliases()
{
  return _("split-frequency|healing|cloning|stamp|blur|fill|wavelets|spot removal");
}


const char **description(dt_iop_module_t *self)
{
  return dt_iop_set_description(self, _("remove and clone spots,\n"
                                        "perform split-frequency skin editing"),
                                      _("corrective"),
                                      _("linear, RGB, scene-referred"),
                                      _("geometric and frequential, RGB"),
                                      _("linear, RGB, scene-referred"));
}

int default_group()
{
  return IOP_GROUP_CORRECT | IOP_GROUP_EFFECTS;
}

int flags()
{
  return IOP_FLAGS_SUPPORTS_BLENDING | IOP_FLAGS_NO_MASKS;
}

dt_iop_colorspace_type_t default_colorspace(dt_iop_module_t *self,
                                            dt_dev_pixelpipe_t *pipe,
                                            dt_dev_pixelpipe_iop_t *piece)
{
  return IOP_CS_RGB;
}

int operation_tags_filter()
{
  // switch off cropping and decoration, we want to see the full image.
  return IOP_TAG_DECORATION | IOP_TAG_CROPPING;
}

int legacy_params(dt_iop_module_t *self,
                  const void *const old_params,
                  const int old_version,
                  void **new_params,
                  int32_t *new_params_size,
                  int *new_version)
{
  typedef struct dt_iop_retouch_params_v3_t
  {
    dt_iop_retouch_form_data_t rt_forms[RETOUCH_NO_FORMS]; // array of masks index and additional data

    dt_iop_retouch_algo_type_t algorithm; // $DEFAULT: DT_IOP_RETOUCH_HEAL clone, heal, blur, fill

    int num_scales;       // $DEFAULT: 0 number of wavelets scales
    int curr_scale;       // $DEFAULT: 0 current wavelet scale
    int merge_from_scale; // $DEFAULT: 0

    float preview_levels[3];

    dt_iop_retouch_blur_types_t blur_type; // $DEFAULT: DT_IOP_RETOUCH_BLUR_GAUSSIAN $DESCRIPTION: "blur type" gaussian, bilateral
    float blur_radius; // $MIN: 0.1 $MAX: 200.0 $DEFAULT: 10.0 $DESCRIPTION: "blur radius" radius for blur algorithm

    dt_iop_retouch_fill_modes_t fill_mode; // $DEFAULT: DT_IOP_RETOUCH_FILL_ERASE $DESCRIPTION: "fill mode" mode for fill algorithm, erase or fill with color
    float fill_color[3];   // $DEFAULT: 0.0 color for fill algorithm
    float fill_brightness; // $MIN: -1.0 $MAX: 1.0 $DESCRIPTION: "brightness" value to be added to the color
    int max_heal_iter;     // $DEFAULT: 2000 $DESCRIPTION: "max_iter" number of iterations for heal algorithm
  } dt_iop_retouch_params_v3_t;

  if(old_version == 1)
  {
    typedef struct dt_iop_retouch_form_data_v1_t
    {
      dt_mask_id_t formid; // from masks, form->formid
      int scale;  // 0==original image; 1..RETOUCH_MAX_SCALES==scale; RETOUCH_MAX_SCALES+1==residual
      dt_iop_retouch_algo_type_t algorithm; // clone, heal, blur, fill

      dt_iop_retouch_blur_types_t blur_type; // gaussian, bilateral
      float blur_radius;                     // radius for blur algorithm

      dt_iop_retouch_fill_modes_t fill_mode; // mode for fill algorithm, erase or fill with color
      float fill_color[3];                   // color for fill algorithm
      float fill_brightness;                 // value to be added to the color
    } dt_iop_retouch_form_data_v1_t;
    typedef struct dt_iop_retouch_params_v1_t
    {
      dt_iop_retouch_form_data_v1_t rt_forms[RETOUCH_NO_FORMS]; // array of masks index and additional data

      dt_iop_retouch_algo_type_t algorithm; // $DEFAULT: DT_IOP_RETOUCH_HEAL clone, heal, blur, fill

      int num_scales;       // $DEFAULT: 0 number of wavelets scales
      int curr_scale;       // $DEFAULT: 0 current wavelet scale
      int merge_from_scale; // $DEFAULT: 0

      float preview_levels[3];

      dt_iop_retouch_blur_types_t blur_type; // $DEFAULT: DT_IOP_RETOUCH_BLUR_GAUSSIAN $DESCRIPTION: "blur type"
                                             // gaussian, bilateral
      float blur_radius; // $MIN: 0.1 $MAX: 200.0 $DEFAULT: 10.0 $DESCRIPTION: "blur radius" radius for blur
                         // algorithm

      dt_iop_retouch_fill_modes_t fill_mode; // $DEFAULT: DT_IOP_RETOUCH_FILL_ERASE $DESCRIPTION: "fill mode" mode
                                             // for fill algorithm, erase or fill with color
      float fill_color[3];                   // $DEFAULT: 0.0 color for fill algorithm
      float fill_brightness; // $MIN: -1.0 $MAX: 1.0 $DESCRIPTION: "brightness" value to be added to the color
    } dt_iop_retouch_params_v1_t;

    const dt_iop_retouch_params_v1_t *o = (dt_iop_retouch_params_v1_t *)old_params;
    dt_iop_retouch_params_v3_t *n = malloc(sizeof(dt_iop_retouch_params_v3_t));

    for(int i = 0; i < RETOUCH_NO_FORMS; i++)
    {
      dt_iop_retouch_form_data_v1_t of = o->rt_forms[i];
      n->rt_forms[i].algorithm = of.algorithm;
      n->rt_forms[i].blur_radius = of.blur_radius;
      n->rt_forms[i].blur_type = of.blur_type;
      n->rt_forms[i].distort_mode = 1;
      n->rt_forms[i].fill_brightness = of.fill_brightness;
      n->rt_forms[i].fill_color[0] = of.fill_color[0];
      n->rt_forms[i].fill_color[1] = of.fill_color[1];
      n->rt_forms[i].fill_color[2] = of.fill_color[2];
      n->rt_forms[i].fill_mode = of.fill_mode;
      n->rt_forms[i].formid = of.formid;
      n->rt_forms[i].scale = of.scale;
    }
    n->algorithm = o->algorithm;
    n->blur_radius = o->blur_radius;
    n->blur_type = o->blur_type;
    n->curr_scale = o->curr_scale;
    n->fill_brightness = o->fill_brightness;
    n->fill_color[0] = o->fill_color[0];
    n->fill_color[1] = o->fill_color[1];
    n->fill_color[2] = o->fill_color[2];
    n->fill_mode = o->fill_mode;
    n->merge_from_scale = o->merge_from_scale;
    n->num_scales = o->num_scales;
    n->preview_levels[0] = o->preview_levels[0];
    n->preview_levels[1] = o->preview_levels[1];
    n->preview_levels[2] = o->preview_levels[2];

    n->max_heal_iter = 1000;

    *new_params = n;
    *new_params_size = sizeof(dt_iop_retouch_params_v3_t);
    *new_version = 3;
    return 0;
  }

  if(old_version == 2)
  {
    typedef struct dt_iop_retouch_params_v2_t
    {
      dt_iop_retouch_form_data_t rt_forms[RETOUCH_NO_FORMS]; // array of masks index and additional data

      dt_iop_retouch_algo_type_t algorithm; // $DEFAULT: DT_IOP_RETOUCH_HEAL clone, heal, blur, fill

      int num_scales;       // $DEFAULT: 0 number of wavelets scales
      int curr_scale;       // $DEFAULT: 0 current wavelet scale
      int merge_from_scale; // $DEFAULT: 0

      float preview_levels[3];

      dt_iop_retouch_blur_types_t blur_type; // $DEFAULT: DT_IOP_RETOUCH_BLUR_GAUSSIAN $DESCRIPTION: "blur type" gaussian, bilateral
      float blur_radius; // $MIN: 0.1 $MAX: 200.0 $DEFAULT: 10.0 $DESCRIPTION: "blur radius" radius for blur algorithm

      dt_iop_retouch_fill_modes_t fill_mode; // $DEFAULT: DT_IOP_RETOUCH_FILL_ERASE $DESCRIPTION: "fill mode" mode for fill algorithm, erase or fill with color
      float fill_color[3];   // $DEFAULT: 0.0 color for fill algorithm
      float fill_brightness; // $MIN: -1.0 $MAX: 1.0 $DESCRIPTION: "brightness" value to be added to the color
    } dt_iop_retouch_params_v2_t;

    const dt_iop_retouch_params_v2_t *o = (dt_iop_retouch_params_v2_t *)old_params;
    dt_iop_retouch_params_v3_t *n = malloc(sizeof(dt_iop_retouch_params_v3_t));

    memcpy(n, o, sizeof(dt_iop_retouch_params_v2_t));

    n->max_heal_iter = 1000;

    *new_params = n;
    *new_params_size = sizeof(dt_iop_retouch_params_v3_t);
    *new_version = 3;
    return 0;
  }
  return 1;
}

static int rt_get_index_from_formid(const dt_iop_retouch_params_t *p, const dt_mask_id_t formid)
{
  int index = -1;
  if(dt_is_valid_maskid(formid))
  {
    int i = 0;

    while(index == -1 && i < RETOUCH_NO_FORMS)
    {
      if(p->rt_forms[i].formid == formid) index = i;
      i++;
    }
  }
  return index;
}

static dt_mask_id_t rt_get_selected_shape_id()
{
  return darktable.develop->mask_form_selected_id;
}

static dt_masks_point_group_t *rt_get_mask_point_group(dt_iop_module_t *self,
                                                       const dt_mask_id_t formid)
{
  dt_masks_point_group_t *form_point_group = NULL;

  const dt_develop_blend_params_t *bp = self->blend_params;
  if(!bp) return form_point_group;

  const dt_masks_form_t *grp = dt_masks_get_from_id(self->dev, bp->mask_id);
  if(grp && (grp->type & DT_MASKS_GROUP))
  {
    for(const GList *forms = grp->points; forms; forms = g_list_next(forms))
    {
      dt_masks_point_group_t *grpt = forms->data;
      if(grpt->formid == formid)
      {
        form_point_group = grpt;
        break;
      }
    }
  }

  return form_point_group;
}

static float rt_get_shape_opacity(dt_iop_module_t *self,
                                  const dt_mask_id_t formid)
{
  dt_masks_point_group_t *grpt = rt_get_mask_point_group(self, formid);
  return (grpt) ? grpt->opacity : 0.0f;
}

// the fill color is stored in the RGB of the pipe at the module's position
// (camera RGB for raws, as retouch comes before colorin), while the color
// button shows and returns device values of the display. without profiles
// usable with matrices the values are passed through unconverted, as before
static gboolean _fill_color_profiles(const dt_iop_module_t *self,
                                     const dt_iop_order_iccprofile_info_t **pipe_profile,
                                     const dt_iop_order_iccprofile_info_t **gui_profile)
{
  if(!self->dev || !self->dev->full.pipe) return FALSE;

  *pipe_profile = dt_ioppr_get_pipe_current_profile_info(self, self->dev->full.pipe);
  *gui_profile = dt_ioppr_get_gui_profile_info(self->dev);

  return *pipe_profile && *gui_profile
    && dt_is_valid_colormatrix((*pipe_profile)->matrix_in[0][0])
    && dt_is_valid_colormatrix((*pipe_profile)->matrix_out[0][0]);
}

static void _fill_color_to_gui(const dt_iop_module_t *self,
                               const float fill_color[3],
                               GdkRGBA *c)
{
  dt_aligned_pixel_t RGB = { fill_color[0], fill_color[1], fill_color[2], 0.0f };

  const dt_iop_order_iccprofile_info_t *pipe_profile = NULL;
  const dt_iop_order_iccprofile_info_t *gui_profile = NULL;
  if(_fill_color_profiles(self, &pipe_profile, &gui_profile))
  {
    dt_aligned_pixel_t XYZ;
    dt_ioppr_rgb_matrix_to_xyz(RGB, XYZ, pipe_profile->matrix_in_transposed,
                               pipe_profile->lut_in, pipe_profile->unbounded_coeffs_in,
                               pipe_profile->lutsize, pipe_profile->nonlinearlut);
    dt_ioppr_xyz_to_rgb_matrix(XYZ, RGB, gui_profile->matrix_out_transposed,
                               gui_profile->lut_out, gui_profile->unbounded_coeffs_out,
                               gui_profile->lutsize, gui_profile->nonlinearlut);
  }

  c->red = CLIP(RGB[0]);
  c->green = CLIP(RGB[1]);
  c->blue = CLIP(RGB[2]);
  c->alpha = 1.0;
}

static void _fill_color_from_gui(const dt_iop_module_t *self,
                                 const GdkRGBA *c,
                                 float fill_color[3])
{
  dt_aligned_pixel_t RGB = { c->red, c->green, c->blue, 0.0f };

  const dt_iop_order_iccprofile_info_t *pipe_profile = NULL;
  const dt_iop_order_iccprofile_info_t *gui_profile = NULL;
  if(_fill_color_profiles(self, &pipe_profile, &gui_profile))
  {
    dt_aligned_pixel_t XYZ;
    dt_ioppr_rgb_matrix_to_xyz(RGB, XYZ, gui_profile->matrix_in_transposed,
                               gui_profile->lut_in, gui_profile->unbounded_coeffs_in,
                               gui_profile->lutsize, gui_profile->nonlinearlut);
    dt_ioppr_xyz_to_rgb_matrix(XYZ, RGB, pipe_profile->matrix_out_transposed,
                               pipe_profile->lut_out, pipe_profile->unbounded_coeffs_out,
                               pipe_profile->lutsize, pipe_profile->nonlinearlut);
  }

  for_three_channels(k) fill_color[k] = RGB[k];
}

static void rt_display_selected_fill_color(const dt_iop_module_t *self)
{
  const dt_iop_retouch_gui_data_t *g = self->gui_data;
  const dt_iop_retouch_params_t *p = self->params;

  GdkRGBA c;
  _fill_color_to_gui(self, p->fill_color, &c);
  gtk_color_chooser_set_rgba(GTK_COLOR_CHOOSER(g->colorpick), &c);
}

static void rt_show_hide_controls(const dt_iop_module_t *self)
{
  dt_iop_retouch_gui_data_t *g = self->gui_data;
  dt_iop_retouch_params_t *p = self->params;

  const int creation_continuous =
    (darktable.develop->form_gui
     && darktable.develop->form_gui->creation_continuous
     && darktable.develop->form_gui->creation_continuous_module == self);

  switch(p->algorithm)
  {
    case DT_IOP_RETOUCH_HEAL:
      gtk_widget_hide(GTK_WIDGET(g->vbox_blur));
      gtk_widget_hide(GTK_WIDGET(g->vbox_fill));
      break;
    case DT_IOP_RETOUCH_BLUR:
      gtk_widget_show(GTK_WIDGET(g->vbox_blur));
      gtk_widget_hide(GTK_WIDGET(g->vbox_fill));
      break;
    case DT_IOP_RETOUCH_FILL:
      gtk_widget_hide(GTK_WIDGET(g->vbox_blur));
      gtk_widget_show(GTK_WIDGET(g->vbox_fill));
      if(p->fill_mode == DT_IOP_RETOUCH_FILL_COLOR)
        gtk_widget_show(GTK_WIDGET(g->hbox_color_pick));
      else
        gtk_widget_hide(GTK_WIDGET(g->hbox_color_pick));
      break;
    case DT_IOP_RETOUCH_CLONE:
    default:
      gtk_widget_hide(GTK_WIDGET(g->vbox_blur));
      gtk_widget_hide(GTK_WIDGET(g->vbox_fill));
      break;
  }

  if(self->request_operation_display & RT_DISPLAY_SCALE)
    gtk_widget_show(GTK_WIDGET(g->vbox_preview_scale));
  else
    gtk_widget_hide(GTK_WIDGET(g->vbox_preview_scale));

  const dt_masks_form_t *form =
    dt_masks_get_from_id(darktable.develop, rt_get_selected_shape_id());
  if(form && !creation_continuous)
    gtk_widget_show(GTK_WIDGET(g->sl_mask_opacity));
  else
    gtk_widget_hide(GTK_WIDGET(g->sl_mask_opacity));
}

static void rt_display_selected_shapes_lbl(dt_iop_retouch_gui_data_t *g)
{
  const dt_masks_form_t *form =
    dt_masks_get_from_id(darktable.develop, rt_get_selected_shape_id());
  if(form)
    gtk_label_set_text(g->label_form_selected, form->name);
  else
    gtk_label_set_text(g->label_form_selected, _("none"));
}

static int rt_get_selected_shape_index(dt_iop_retouch_params_t *p)
{
  return rt_get_index_from_formid(p, rt_get_selected_shape_id());
}

static void rt_shape_selection_changed(dt_iop_module_t *self)
{
  dt_iop_retouch_params_t *p = self->params;
  dt_iop_retouch_gui_data_t *g = self->gui_data;

  DT_ENTER_GUI_UPDATE();

  gboolean selection_changed = FALSE;

  const int index = rt_get_selected_shape_index(p);
  if(index >= 0)
  {
    const float opacity = rt_get_shape_opacity(self, p->rt_forms[index].formid);
    if(opacity >= 0.0f)
      dt_bauhaus_slider_set(g->sl_mask_opacity, opacity);

    if(p->rt_forms[index].algorithm == DT_IOP_RETOUCH_BLUR)
    {
      p->blur_type = p->rt_forms[index].blur_type;
      p->blur_radius = p->rt_forms[index].blur_radius;

      dt_bauhaus_combobox_set(g->cmb_blur_type, p->blur_type);
      dt_bauhaus_slider_set(g->sl_blur_radius, p->blur_radius);

      selection_changed = TRUE;
    }
    else if(p->rt_forms[index].algorithm == DT_IOP_RETOUCH_FILL)
    {
      p->fill_mode = p->rt_forms[index].fill_mode;
      p->fill_brightness = p->rt_forms[index].fill_brightness;
      p->fill_color[0] = p->rt_forms[index].fill_color[0];
      p->fill_color[1] = p->rt_forms[index].fill_color[1];
      p->fill_color[2] = p->rt_forms[index].fill_color[2];

      dt_bauhaus_slider_set(g->sl_fill_brightness, p->fill_brightness);
      dt_bauhaus_combobox_set(g->cmb_fill_mode, p->fill_mode);
      rt_display_selected_fill_color(self);

      selection_changed = TRUE;
    }

    if(p->algorithm != p->rt_forms[index].algorithm)
    {
      p->algorithm = p->rt_forms[index].algorithm;

      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_clone),
                                   (p->algorithm == DT_IOP_RETOUCH_CLONE));
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_heal),
                                   (p->algorithm == DT_IOP_RETOUCH_HEAL));
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_blur),
                                   (p->algorithm == DT_IOP_RETOUCH_BLUR));
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_fill),
                                   (p->algorithm == DT_IOP_RETOUCH_FILL));

      selection_changed = TRUE;
    }

    if(selection_changed) rt_show_hide_controls(self);
  }

  rt_display_selected_shapes_lbl(g);

  const gboolean creation_continuous =
    (darktable.develop->form_gui
     && darktable.develop->form_gui->creation_continuous
     && darktable.develop->form_gui->creation_continuous_module == self);

  if(index >= 0 && !creation_continuous)
    gtk_widget_show(GTK_WIDGET(g->sl_mask_opacity));
  else
    gtk_widget_hide(GTK_WIDGET(g->sl_mask_opacity));

  DT_LEAVE_GUI_UPDATE();

  if(selection_changed)
    dt_dev_add_history_item(darktable.develop, self, TRUE);
}

//---------------------------------------------------------------------------------
// helpers
//---------------------------------------------------------------------------------

static void rt_masks_form_change_opacity(dt_iop_module_t *self,
                                         const dt_mask_id_t formid,
                                         const float opacity)
{
  dt_masks_point_group_t *grpt = rt_get_mask_point_group(self, formid);
  if(grpt)
  {
    const float new_opacity = CLAMP(opacity, 0.05f, 1.0f);
    if(!feqf(grpt->opacity, new_opacity, 1e-6))
    {
      grpt->opacity = new_opacity;
      dt_conf_set_float("plugins/darkroom/masks/opacity", grpt->opacity);
      dt_dev_add_masks_history_item(darktable.develop, self, TRUE);
    }
  }
}

static void rt_paste_forms_from_scale(dt_iop_retouch_params_t *p,
                                      const int source_scale,
                                      const int dest_scale)
{
  if(source_scale != dest_scale && source_scale >= 0 && dest_scale >= 0)
  {
    for(int i = 0; i < RETOUCH_NO_FORMS; i++)
    {
      if(p->rt_forms[i].scale == source_scale)
        p->rt_forms[i].scale = dest_scale;
    }
  }
}

static gboolean rt_allow_create_form(const dt_iop_module_t *self)
{
  gboolean allow = TRUE;

  const dt_iop_retouch_params_t *p = self->params;
  if(p)
  {
    allow = (p->rt_forms[RETOUCH_NO_FORMS - 1].formid == NO_MASKID);
  }
  return allow;
}

static void rt_reset_form_creation(GtkWidget *widget,
                                   dt_iop_module_t *self)
{
  const dt_iop_retouch_gui_data_t *g = self->gui_data;

  if(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(g->bt_path))
     || gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(g->bt_circle))
     || gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(g->bt_ellipse))
     || gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(g->bt_brush)))
  {
    // we unset the creation mode
    dt_masks_change_form_gui(NULL);
    darktable.develop->form_gui->creation_continuous = FALSE;
    darktable.develop->form_gui->creation_continuous_module = NULL;
  }

  if(widget != g->bt_path)
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_path), FALSE);
  if(widget != g->bt_circle)
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_circle), FALSE);
  if(widget != g->bt_ellipse)
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_ellipse), FALSE);
  if(widget != g->bt_brush)
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_brush), FALSE);

  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_edit_masks), FALSE);
  dt_iop_request_operation_display(self, self->request_operation_display & ~(RT_DISPLAY_MASK | RT_SUPPRESS));
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_showmask), FALSE);
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_suppress), FALSE);
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->colorpicker), FALSE);
}

static void rt_show_forms_for_current_scale(dt_iop_module_t *self)
{
  if(!self->enabled
     || darktable.develop->gui_module != self
     || darktable.develop->form_gui->creation
     || darktable.develop->form_gui->creation_continuous)
    return;

  dt_iop_retouch_params_t *p = self->params;
  dt_iop_gui_blend_data_t *bd = self->blend_data;
  dt_iop_retouch_gui_data_t *g = self->gui_data;
  if(bd == NULL) return;

  const int scale = p->curr_scale;
  int count = 0;

  // check if there is a shape on this scale
  for(int i = 0; i < RETOUCH_NO_FORMS && count == 0; i++)
  {
    if(dt_is_valid_maskid(p->rt_forms[i].formid)
       && p->rt_forms[i].scale == scale)
      count++;
  }

  // if there are shapes on this scale, make the cut shapes button sensitive
  gtk_widget_set_sensitive(g->bt_copy_scale, count > 0);

  // if no shapes on this scale, we hide all
  if(bd->masks_shown == DT_MASKS_EDIT_OFF || count == 0)
  {
    dt_masks_change_form_gui(NULL);

    if(g)
      gtk_toggle_button_set_active
        (GTK_TOGGLE_BUTTON(g->bt_edit_masks),
         (bd->masks_shown != DT_MASKS_EDIT_OFF)
         && (darktable.develop->gui_module == self));

    dt_control_queue_redraw_center();
    return;
  }

  // else, we create a new from group with the shapes and display it
  dt_masks_form_t *grp = dt_masks_create_ext(DT_MASKS_GROUP);
  for(int i = 0; i < RETOUCH_NO_FORMS; i++)
  {
    if(p->rt_forms[i].scale == scale)
    {
      const dt_mask_id_t grid = self->blend_params->mask_id;
      const dt_mask_id_t formid = p->rt_forms[i].formid;
      dt_masks_form_t *form = dt_masks_get_from_id(darktable.develop, formid);
      if(form)
      {
        dt_masks_point_group_t *fpt = calloc(1, sizeof(dt_masks_point_group_t));
        fpt->formid = formid;
        fpt->parentid = grid;
        fpt->state = DT_MASKS_STATE_USE;
        fpt->opacity = 1.0f;
        fpt->group_opacity = 1.0f;
        grp->points = g_list_append(grp->points, fpt);
      }
    }
  }

  dt_masks_form_t *grp2 = dt_masks_create_ext(DT_MASKS_GROUP);
  grp2->formid = NO_MASKID;
  dt_masks_group_ungroup(grp2, grp);
  dt_masks_change_form_gui(grp2);
  darktable.develop->form_gui->edit_mode = bd->masks_shown;

  if(g)
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_edit_masks),
                                 (bd->masks_shown != DT_MASKS_EDIT_OFF)
                                 && (darktable.develop->gui_module == self));

  dt_control_queue_redraw_center();
}

// called if a shape is added or deleted
static void rt_resynch_params(dt_iop_module_t *self)
{
  dt_iop_retouch_params_t *p = self->params;
  dt_develop_blend_params_t *bp = self->blend_params;

  dt_iop_retouch_form_data_t forms_d[RETOUCH_NO_FORMS];
  memset(forms_d, 0, sizeof(dt_iop_retouch_form_data_t) * RETOUCH_NO_FORMS);

  // we go through all forms in blend params
  dt_masks_form_t *grp = dt_masks_get_from_id(darktable.develop, bp->mask_id);
  if(grp && (grp->type & DT_MASKS_GROUP))
  {
    int new_form_index = 0;
    for(GList *forms = grp->points;
        (new_form_index < RETOUCH_NO_FORMS) && forms;
        forms = g_list_next(forms))
    {
      dt_masks_point_group_t *grpt = forms->data;
      if(grpt)
      {
        const dt_mask_id_t formid = grpt->formid;

        // search for the form on the shapes array
        const int form_index = rt_get_index_from_formid(p, formid);

        // if it exists copy it to the new array
        if(form_index >= 0)
        {
          forms_d[new_form_index] = p->rt_forms[form_index];

          new_form_index++;
        }
        else
        {
          // if it does not exists add it to the new array
          const dt_masks_form_t *parent_form =
            dt_masks_get_from_id(darktable.develop, formid);

          if(parent_form)
          {
            forms_d[new_form_index].formid = formid;
            forms_d[new_form_index].scale = p->curr_scale;
            forms_d[new_form_index].algorithm = p->algorithm;
            forms_d[new_form_index].distort_mode = 2;

            switch(forms_d[new_form_index].algorithm)
            {
              case DT_IOP_RETOUCH_BLUR:
                forms_d[new_form_index].blur_type = p->blur_type;
                forms_d[new_form_index].blur_radius = p->blur_radius;
                break;
              case DT_IOP_RETOUCH_FILL:
                forms_d[new_form_index].fill_mode = p->fill_mode;
                forms_d[new_form_index].fill_color[0] = p->fill_color[0];
                forms_d[new_form_index].fill_color[1] = p->fill_color[1];
                forms_d[new_form_index].fill_color[2] = p->fill_color[2];
                forms_d[new_form_index].fill_brightness = p->fill_brightness;
                break;
              default:
                break;
            }

            new_form_index++;
          }
        }
      }
    }
  }

  memcpy(p->rt_forms, forms_d, sizeof(p->rt_forms));
}

static gboolean rt_masks_form_is_in_roi(dt_iop_module_t *self,
                                        const dt_dev_pixelpipe_iop_t *piece,
                                        dt_masks_form_t *form,
                                        const dt_iop_roi_t *roi_in,
                                        const dt_iop_roi_t *roi_out,
                                        dt_iop_roi_t *bounds)
{
  // we get the area for the form
  int fl, ft, fw, fh;

  if(!dt_masks_get_area(self, piece, form, &fw, &fh, &fl, &ft)) return FALSE;

  *bounds = (dt_iop_roi_t){ fl, ft, fw, fh, 1.f };

  // is the form outside of the roi?
  fw *= roi_in->scale, fh *= roi_in->scale, fl *= roi_in->scale, ft *= roi_in->scale;

  if(ft >= roi_out->y + roi_out->height
     || ft + fh <= roi_out->y
     || fl >= roi_out->x + roi_out->width
     || fl + fw <= roi_out->x)
    return FALSE;

  return TRUE;
}

static void rt_masks_point_denormalize(const dt_dev_pixelpipe_iop_t *piece,
                                       const dt_iop_roi_t *roi,
                                       const float *points,
                                       size_t points_count,
                                       float *new)
{
  const float scalex = piece->pipe->iwidth * roi->scale;
  const float  scaley = piece->pipe->iheight * roi->scale;

  for(size_t i = 0; i < points_count * 2; i += 2)
  {
    new[i] = points[i] * scalex;
    new[i + 1] = points[i + 1] * scaley;
  }
}

static int rt_masks_point_calc_delta(dt_iop_module_t *self,
                                     const dt_dev_pixelpipe_iop_t *piece,
                                     const dt_iop_roi_t *roi,
                                     const float *target,
                                     const float *source,
                                     float *dx,
                                     float *dy,
                                     const int distort_mode)
{
  // if distort_mode==1 we don't scale at the right place, hence false
  // positions if there's distortion before this module. we keep it
  // for backward compatibility only. all new forms have
  // distort_mode==2
  dt_boundingbox_t points;
  if(distort_mode == 1)
  {
    rt_masks_point_denormalize(piece, roi, target, 1, points);
    rt_masks_point_denormalize(piece, roi, source, 1, points + 2);
  }
  else
  {
    points[0] = target[0] * piece->pipe->iwidth;
    points[1] = target[1] * piece->pipe->iheight;
    points[2] = source[0] * piece->pipe->iwidth;
    points[3] = source[1] * piece->pipe->iheight;
  }

  const int res = dt_dev_pixelpipe_transform(piece->pipe, FALSE, piece->iop_order,
                                                DT_DEV_TRANSFORM_DIR_BACK_INCL,
                                                points, 2);
  if(!res) return res;

  if(distort_mode == 1)
  {
    *dx = points[0] - points[2];
    *dy = points[1] - points[3];
  }
  else
  {
    *dx = (points[0] - points[2]) * roi->scale;
    *dy = (points[1] - points[3]) * roi->scale;
  }

  return res;
}

/* returns (dx dy) to get from the source to the destination */
static int rt_masks_get_transform_to_destination(dt_iop_module_t *self,
                                             const dt_dev_pixelpipe_iop_t *piece,
                                             const dt_iop_roi_t *roi,
                                             dt_masks_form_t *form,
                                             float *dx,
                                             float *dy,
                                             float *angle,
                                             const int distort_mode)
{
  int res = 0;

  if(form->type & DT_MASKS_PATH)
  {
    const dt_masks_point_path_t *pt = form->points->data;

    res = rt_masks_point_calc_delta(self, piece, roi, pt->corner,
                                    form->source, dx, dy, distort_mode);
  }
  else if(form->type & DT_MASKS_BRUSH)
  {
    const dt_masks_point_brush_t *pt = form->points->data;

    res = rt_masks_point_calc_delta(self, piece, roi, pt->corner,
                                    form->source, dx, dy, distort_mode);
  }
  else if(form->type & DT_MASKS_CIRCLE)
  {
    const dt_masks_point_circle_t *pt = form->points->data;

    res = rt_masks_point_calc_delta(self, piece, roi, pt->center,
                                    form->source, dx, dy, distort_mode);
  }
  else if(form->type & DT_MASKS_ELLIPSE)
  {
    const dt_masks_point_ellipse_t *pt = form->points->data;

    res = rt_masks_point_calc_delta(self, piece, roi, pt->center,
                                    form->source, dx, dy, distort_mode);
  }

  if(angle)
    *angle = form->source[2];

  return res;
}

static void _clamp_levels(float levels_new[3])
{
  // if all zero make it gray
  if(levels_new[0] == 0.f && levels_new[1] == 0.f && levels_new[2] == 0.f)
  {
    levels_new[0] = -1.5f;
    levels_new[1] = 0.f;
    levels_new[2] = 1.5f;
  }

  // check the range
  if(levels_new[2] < levels_new[0] + 0.05f * 2.f)
    levels_new[2] = levels_new[0] + 0.05f * 2.f;
  if(levels_new[1] < levels_new[0] + 0.05f)
    levels_new[1] = levels_new[0] + 0.05f;
  if(levels_new[1] > levels_new[2] - 0.05f)
    levels_new[1] = levels_new[2] - 0.05f;

  {
    // set the new value but keep the middle proportional
    const float left = MAX(levels_new[0], RETOUCH_PREVIEW_LVL_MIN);
    const float right = MIN(levels_new[2], RETOUCH_PREVIEW_LVL_MAX);

    const float percentage =
      (levels_new[1] - levels_new[0]) / (levels_new[2] - levels_new[0]);
    levels_new[1] = left + (right - left) * percentage;
    levels_new[0] = left;
    levels_new[2] = right;
  }
}

static gboolean rt_shape_is_being_added(dt_iop_module_t *self,
                                        const dt_masks_type_t shape_type)
{
  gboolean being_added = FALSE;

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
          if(form)
            being_added = (form->type & shape_type);
        }
      }
    }
    else
      being_added = (self->dev->form_visible->type & shape_type);
  }
  return being_added;
}

static gboolean rt_add_shape(GtkWidget *widget,
                             const int creation_continuous,
                             dt_iop_module_t *self)
{
  //turn module on (else shape creation won't work)
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(self->off), TRUE);

  //switch mask edit mode off
  dt_iop_gui_blend_data_t *bd = self->blend_data;
  if(bd) bd->masks_shown = DT_MASKS_EDIT_OFF;

  const gboolean allow = rt_allow_create_form(self);
  if(allow)
  {
    rt_reset_form_creation(widget, self);

    if(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(widget)))
    {
      rt_show_forms_for_current_scale(self);

      return FALSE;
    }

    dt_iop_retouch_params_t *p = self->params;
    dt_iop_retouch_gui_data_t *g = self->gui_data;

    // we want to be sure that the iop has focus
    dt_iop_request_focus(self);

    dt_masks_type_t type = DT_MASKS_CIRCLE;
    if(widget == g->bt_path)
      type = DT_MASKS_PATH;
    else if(widget == g->bt_circle)
      type = DT_MASKS_CIRCLE;
    else if(widget == g->bt_ellipse)
      type = DT_MASKS_ELLIPSE;
    else if(widget == g->bt_brush)
      type = DT_MASKS_BRUSH;

    // we create the new form
    dt_masks_form_t *spot = NULL;
    if(p->algorithm == DT_IOP_RETOUCH_CLONE
       || p->algorithm == DT_IOP_RETOUCH_HEAL)
      spot = dt_masks_create(type | DT_MASKS_CLONE);
    else
      spot = dt_masks_create(type | DT_MASKS_NON_CLONE);

    dt_masks_change_form_gui(spot);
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
  }
  else
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(widget), FALSE);

  return !allow;
}

//---------------------------------------------------------------------------------
// GUI callbacks
//---------------------------------------------------------------------------------

static void rt_colorpick_color_set_callback(GtkColorButton *widget,
                                            dt_iop_module_t *self)
{
  DT_GUARD_GUI_UPDATE();
  dt_iop_retouch_params_t *p = self->params;

  // turn off the other color picker
  dt_iop_color_picker_reset(self, TRUE);

  GdkRGBA c;
  gtk_color_chooser_get_rgba(GTK_COLOR_CHOOSER(widget), &c);
  _fill_color_from_gui(self, &c, p->fill_color);

  const int index = rt_get_selected_shape_index(p);
  if(index >= 0)
  {
    if(p->rt_forms[index].algorithm == DT_IOP_RETOUCH_FILL)
    {
      p->rt_forms[index].fill_color[0] = p->fill_color[0];
      p->rt_forms[index].fill_color[1] = p->fill_color[1];
      p->rt_forms[index].fill_color[2] = p->fill_color[2];
    }
  }

  dt_dev_add_history_item(darktable.develop, self, TRUE);
}

// wavelet decompose bar
#define RT_WDBAR_INSET 0.2f
#define lw DT_PIXEL_APPLY_DPI(1.0f)

static void rt_update_wd_bar_labels(const dt_iop_retouch_params_t *p,
                                    dt_iop_retouch_gui_data_t *g)
{
  char text[256];

  snprintf(text, sizeof(text), "%i", p->curr_scale);
  gtk_label_set_text(g->lbl_curr_scale, text);

  snprintf(text, sizeof(text), "%i", p->num_scales);
  gtk_label_set_text(g->lbl_num_scales, text);

  snprintf(text, sizeof(text), "%i", p->merge_from_scale);
  gtk_label_set_text(g->lbl_merge_from_scale, text);
}

static gboolean _neutral_levels(const float levels[3])
{
  return levels[0] == RETOUCH_PREVIEW_LVL_MIN && levels[1] == 0.f
    && levels[2] == RETOUCH_PREVIEW_LVL_MAX;
}

static void _request_scale(dt_iop_module_t *self, int display)
{
  const dt_iop_retouch_params_t *const p = self->params;
  const dt_iop_retouch_gui_data_t *const g = self->gui_data;
  // only a displayed detail layer can supply the initial preview levels
  if(!(display & RT_DISPLAY_SCALE) || p->curr_scale <= 0 || p->curr_scale > p->num_scales)
    display &= ~RT_AUTO_LEVELS;
  else if(!g->levels_initialized && _neutral_levels(p->preview_levels))
    display |= RT_AUTO_LEVELS;
  dt_iop_request_operation_display(self, display);
}

static void rt_num_scales_update(const int _num_scales,
                                 dt_iop_module_t *self)
{
  DT_GUARD_GUI_UPDATE();

  dt_iop_retouch_params_t *p = self->params;
  dt_iop_retouch_gui_data_t *g = self->gui_data;

  const int num_scales = CLAMP(_num_scales, 0, RETOUCH_MAX_SCALES);
  if(p->num_scales == num_scales)
    return;

  p->num_scales = num_scales;

  if(p->num_scales < p->merge_from_scale)
    p->merge_from_scale = p->num_scales;

  _request_scale(self, self->request_operation_display & ~RT_AUTO_LEVELS);

  rt_update_wd_bar_labels(p, g);

  dt_dev_add_history_item(darktable.develop, self, TRUE);
}

static void rt_curr_scale_update(const int _curr_scale, dt_iop_module_t *self)
{
  DT_GUARD_GUI_UPDATE();

  dt_iop_retouch_params_t *p = self->params;
  dt_iop_retouch_gui_data_t *g = self->gui_data;

  const int curr_scale = CLAMP(_curr_scale, 0, RETOUCH_MAX_SCALES + 1);

  if(p->curr_scale == curr_scale)
    return;

  p->curr_scale = curr_scale;

  rt_show_forms_for_current_scale(self);

  _request_scale(self, self->request_operation_display & ~RT_AUTO_LEVELS);
  rt_update_wd_bar_labels(p, g);

  dt_dev_add_history_item(darktable.develop, self, TRUE);
}

static void rt_merge_from_scale_update(const int _merge_from_scale,
                                       dt_iop_module_t *self)
{
  DT_GUARD_GUI_UPDATE();

  dt_iop_retouch_params_t *p = self->params;
  dt_iop_retouch_gui_data_t *g = self->gui_data;

  const int merge_from_scale = CLAMP(_merge_from_scale, 0, p->num_scales);
  if(p->merge_from_scale == merge_from_scale) return;

  p->merge_from_scale = merge_from_scale;

  rt_update_wd_bar_labels(p, g);

  dt_dev_add_history_item(darktable.develop, self, TRUE);
}

static void rt_wdbar_leave_notify(GtkEventControllerMotion *controller, dt_iop_module_t *self)
{
  dt_iop_retouch_gui_data_t *g = self->gui_data;

  g->wdbar_mouse_x = g->wdbar_mouse_y = -1;
  g->curr_scale = -1;
  g->lower_cursor = g->upper_cursor = FALSE;
  g->lower_margin = g->upper_margin = FALSE;

  gtk_widget_queue_draw(g->wd_bar);
}

static void rt_wdbar_button_press(GtkGestureSingle *gesture, gint n_press, gdouble x, gdouble y, dt_iop_module_t *self)
{
  if(DT_IN_GUI_UPDATE())
    return;

  dt_iop_request_focus(self);

  dt_iop_retouch_gui_data_t *g = self->gui_data;
  GtkWidget *widget = dt_gui_get_widget(gesture);
  GtkAllocation allocation;
  gtk_widget_get_allocation(widget, &allocation);
  const int inset = round(RT_WDBAR_INSET * allocation.height);
  const float box_w = (allocation.width - 2.0f * inset) / (float)RETOUCH_NO_SCALES;

  if(gtk_gesture_single_get_current_button(gesture) == GDK_BUTTON_PRIMARY)
  {
    if(g->lower_margin) // bottom slider
    {
      if(g->lower_cursor) // is over the arrow?
        g->is_dragging = DT_IOP_RETOUCH_WDBAR_DRAG_BOTTOM;
      else
        rt_num_scales_update(g->wdbar_mouse_x / box_w, self);
    }
    else if(g->upper_margin) // top slider
    {
      if(g->upper_cursor) // is over the arrow?
        g->is_dragging = DT_IOP_RETOUCH_WDBAR_DRAG_TOP;
      else
        rt_merge_from_scale_update(g->wdbar_mouse_x / box_w, self);
    }
    else if(g->curr_scale >= 0)
      rt_curr_scale_update(g->curr_scale, self);
  }

  gtk_widget_queue_draw(g->wd_bar);
}

static void rt_wdbar_button_release(GtkGestureSingle *gesture, gint n_press, gdouble x, gdouble y, dt_iop_module_t *self)
{
  dt_iop_retouch_gui_data_t *g = self->gui_data;

  if(gtk_gesture_single_get_current_button(gesture) == GDK_BUTTON_PRIMARY)
    g->is_dragging = 0;

  gtk_widget_queue_draw(g->wd_bar);
}

static void rt_wdbar_scrolled(GtkEventControllerScroll *controller, gdouble dx, gdouble dy, dt_iop_module_t *self)
{
  if(DT_IN_GUI_UPDATE())
    return;

  dt_iop_retouch_params_t *p = self->params;
  dt_iop_retouch_gui_data_t *g = self->gui_data;

  dt_iop_request_focus(self);

  if(dy != 0.0)
  {
    if(g->lower_margin) // bottom slider
      rt_num_scales_update(p->num_scales - dy, self);
    else if(g->upper_margin) // top slider
      rt_merge_from_scale_update(p->merge_from_scale - dy, self);
    else if(g->curr_scale >= 0)
      rt_curr_scale_update(p->curr_scale - dy, self);
  }

  gtk_widget_queue_draw(g->wd_bar);
}

static void rt_wdbar_motion_notify(GtkEventControllerMotion *controller,
                                    gdouble x,
                                    gdouble y,
                                    dt_iop_module_t *self)
{
  dt_iop_retouch_gui_data_t *g = self->gui_data;
  dt_iop_retouch_params_t *p = self->params;
  GtkWidget *widget = dt_gui_get_widget(controller);

  GtkAllocation allocation;
  gtk_widget_get_allocation(widget, &allocation);
  const int inset = round(RT_WDBAR_INSET * allocation.height);
  const float box_w = (allocation.width - 2.0f * inset) / (float)RETOUCH_NO_SCALES;
  const float sh = 3.0f * lw + inset;


  /* record mouse position within control */
  g->wdbar_mouse_x = CLAMP(x - inset, 0, allocation.width - 2.0f * inset - 1.0f);
  g->wdbar_mouse_y = y;

  g->curr_scale = g->wdbar_mouse_x / box_w;
  g->lower_cursor = g->upper_cursor = FALSE;
  g->lower_margin = g->upper_margin = FALSE;

  if(g->wdbar_mouse_y <= sh)
  {
    g->upper_margin = TRUE;
    const float middle = box_w * (0.5f + (float)p->merge_from_scale);
    g->upper_cursor = (g->wdbar_mouse_x >= (middle - inset))
      && (g->wdbar_mouse_x <= (middle + inset));
    if(!(g->is_dragging))
      g->curr_scale = -1;
  }
  else if(g->wdbar_mouse_y >= allocation.height - sh)
  {
    g->lower_margin = TRUE;
    const float middle = box_w * (0.5f + (float)p->num_scales);
    g->lower_cursor = (g->wdbar_mouse_x >= (middle - inset))
      && (g->wdbar_mouse_x <= (middle + inset));
    if(!(g->is_dragging))
      g->curr_scale = -1;
  }

  if(g->is_dragging == DT_IOP_RETOUCH_WDBAR_DRAG_BOTTOM)
    rt_num_scales_update(g->curr_scale, self);

  if(g->is_dragging == DT_IOP_RETOUCH_WDBAR_DRAG_TOP)
    rt_merge_from_scale_update(g->curr_scale, self);

  gtk_widget_queue_draw(g->wd_bar);
}

static int rt_scale_has_shapes(dt_iop_retouch_params_t *p,
                               const int scale)
{
  int has_shapes = 0;

  for(int i = 0; i < RETOUCH_NO_FORMS && has_shapes == 0; i++)
    has_shapes = (dt_is_valid_maskid(p->rt_forms[i].formid)
                  && p->rt_forms[i].scale == scale);

  return has_shapes;
}

static gboolean rt_wdbar_draw(GtkWidget *widget,
                              cairo_t *crf,
                              const dt_iop_module_t *self)
{
  dt_iop_retouch_gui_data_t *g = self->gui_data;
  dt_iop_retouch_params_t *p = self->params;


  GdkRGBA border      = {0.066, 0.066, 0.066, 1};
  GdkRGBA original    = {.1, .1, .1, 1};
  GdkRGBA inactive    = {.15, .15, .15, 1};
  GdkRGBA active      = {.35, .35, .35, 1};
  GdkRGBA merge_from  = {.5, .5, .5, 1};
  GdkRGBA residual    = {.8, .8, .8, 1};
  GdkRGBA shapes      = {.75, .5, .0, 1};
  GdkRGBA color;

  float middle;
  dt_iop_retouch_result_t result;
  const int first_scale_visible =
    dt_dev_pixelpipe_read_result(self, &result, sizeof(result)) && result.first_scale_visible > 0
      ? result.first_scale_visible : RETOUCH_MAX_SCALES + 1;

  GtkAllocation allocation;
  gtk_widget_get_allocation(widget, &allocation);

  cairo_surface_t *cst =
    dt_cairo_image_surface_create(CAIRO_FORMAT_ARGB32, allocation.width, allocation.height);
  cairo_t *cr = cairo_create(cst);

  // clear background
  gdk_cairo_set_source_rgba(cr, &inactive);
  cairo_paint(cr);
  cairo_save(cr);

  // geometry
  const int inset = round(RT_WDBAR_INSET * allocation.height);
  const int mk = 2 * inset;
  const float sh = 3.0f * lw + inset;
  const float box_w = (allocation.width - 2.0f * inset) / (float)RETOUCH_NO_SCALES;
  const float box_h = allocation.height - 2.0f * sh;

  // render the boxes
  cairo_set_antialias(cr, CAIRO_ANTIALIAS_NONE);
  for(int i = 0; i < RETOUCH_NO_SCALES; i++)
  {
    // draw box background
    if(i == 0)
      color = original;
    else if(i == p->num_scales + 1)
      color = residual;
    else if(i >= p->merge_from_scale && i <= p->num_scales && p->merge_from_scale > 0)
      color = merge_from;
    else if(i <= p->num_scales)
      color = active;
    else
      color = inactive;

    gdk_cairo_set_source_rgba(cr, &color);
    cairo_rectangle(cr, box_w * i + inset, sh, box_w, box_h);
    cairo_fill(cr);

    // if detail scale is visible at current zoom level inform it
    if(i >= first_scale_visible && i <= p->num_scales)
    {
      gdk_cairo_set_source_rgba(cr, &merge_from);
      cairo_rectangle(cr, box_w * i + inset, lw, box_w, 2.0f * lw);
      cairo_fill(cr);
    }

    // if the scale has shapes inform it
    if(rt_scale_has_shapes(p, i))
    {
      cairo_set_line_width(cr, lw);
      gdk_cairo_set_source_rgba(cr, &shapes);
      cairo_rectangle(cr, box_w * i + inset + lw / 2.0f,
                      allocation.height - sh, box_w - lw, 2.0f * lw);
      cairo_fill(cr);
    }

    // draw the border
    cairo_set_line_width(cr, lw);
    gdk_cairo_set_source_rgba(cr, &border);
    cairo_rectangle(cr, box_w * i + inset, sh, box_w, box_h);
    cairo_stroke(cr);
  }

  cairo_set_antialias(cr, CAIRO_ANTIALIAS_DEFAULT);
  cairo_restore(cr);

  // dot for the current scale
  if(p->curr_scale >= p->merge_from_scale
     && p->curr_scale <= p->num_scales
     && p->merge_from_scale > 0)
    color = active;
  else
    color = merge_from;

  if(p->curr_scale >= 0 && p->curr_scale < RETOUCH_NO_SCALES)
  {
    cairo_set_line_width(cr, lw);
    gdk_cairo_set_source_rgba(cr, &color);
    middle = box_w * (0.5f + (float)p->curr_scale);
    cairo_arc(cr, middle + inset, 0.5f * box_h + sh, 0.5f * inset, 0, 2.0f * M_PI);
    cairo_fill(cr);
    cairo_stroke(cr);
  }

  // mouse hover on a scale
  if(g->curr_scale >= 0)
  {
    cairo_set_line_width(cr, lw);
    if(g->curr_scale == p->num_scales + 1) color = inactive;
    else color = residual;
    gdk_cairo_set_source_rgba(cr, &color);
    cairo_rectangle(cr, box_w * g->curr_scale + inset + lw,
                    sh + lw, box_w - 2.0f * lw, box_h - 2.0f * lw);
    cairo_stroke(cr);
  }

  /* render control points handles */

  // draw number of scales arrow (bottom arrow)
  middle = box_w * (0.5f + (float)p->num_scales);
  if(g->lower_cursor || g->is_dragging == DT_IOP_RETOUCH_WDBAR_DRAG_BOTTOM)
  {
    cairo_set_source_rgb(cr, 0.67, 0.67, 0.67);
    dtgtk_cairo_paint_solid_triangle(cr, middle, box_h + 5.0f * lw,
                                     mk, mk, CPF_DIRECTION_UP, NULL);
  }
  else
  {
    cairo_set_source_rgb(cr, 0.54, 0.54, 0.54);
    dtgtk_cairo_paint_triangle(cr, middle, box_h + 5.0f * lw, mk, mk,
                               CPF_DIRECTION_UP, NULL);
  }

  // draw merge scales arrow (top arrow)
  middle = box_w * (0.5f + (float)p->merge_from_scale);
  if(g->upper_cursor || g->is_dragging == DT_IOP_RETOUCH_WDBAR_DRAG_TOP)
  {
    cairo_set_source_rgb(cr, 0.67, 0.67, 0.67);
    dtgtk_cairo_paint_solid_triangle(cr, middle, 3.0f * lw, mk, mk,
                                     CPF_DIRECTION_DOWN, NULL);
  }
  else
  {
    cairo_set_source_rgb(cr, 0.54, 0.54, 0.54);
    dtgtk_cairo_paint_triangle(cr, middle, 3.0f * lw, mk, mk,
                               CPF_DIRECTION_DOWN, NULL);
  }

  /* push mem surface into widget */
  cairo_destroy(cr);
  cairo_set_source_surface(crf, cst, 0, 0);
  cairo_paint(crf);
  cairo_surface_destroy(cst);

  return TRUE;
}

static float rt_gslider_scale_callback(GtkWidget *self,
                                       const float inval,
                                       const int dir)
{
  float outval;
  switch(dir)
  {
    case GRADIENT_SLIDER_SET:
      outval = (inval - RETOUCH_PREVIEW_LVL_MIN)
        / (RETOUCH_PREVIEW_LVL_MAX - RETOUCH_PREVIEW_LVL_MIN);
      break;
    case GRADIENT_SLIDER_GET:
      outval = (RETOUCH_PREVIEW_LVL_MAX - RETOUCH_PREVIEW_LVL_MIN)
        * inval + RETOUCH_PREVIEW_LVL_MIN;
      break;
    default:
      outval = inval;
  }
  return outval;
}


static void rt_gslider_changed(GtkDarktableGradientSlider *gslider,
                               dt_iop_module_t *self)
{
  dt_iop_retouch_params_t *p = self->params;

  double dlevels[3];

  if(DT_IN_GUI_UPDATE())
    return;

  dt_iop_request_operation_display(self, self->request_operation_display & ~RT_AUTO_LEVELS);
  dtgtk_gradient_slider_multivalue_get_values(gslider, dlevels);

  for(int i = 0; i < 3; i++)
    p->preview_levels[i] = dlevels[i];

  dt_dev_add_history_item(darktable.develop, self, TRUE);

}


void color_picker_apply(dt_iop_module_t *self,
                        GtkWidget *picker,
                        dt_dev_pixelpipe_t *pipe)
{
  dt_iop_retouch_params_t *p = self->params;

  if(fabsf(p->fill_color[0] - self->picked_output_color[0]) < 0.0001f
     && fabsf(p->fill_color[1] - self->picked_output_color[1]) < 0.0001f
     && fabsf(p->fill_color[2] - self->picked_output_color[2]) < 0.0001f)
  {
    // interrupt infinite loops
    return;
  }

  p->fill_color[0] = self->picked_output_color[0];
  p->fill_color[1] = self->picked_output_color[1];
  p->fill_color[2] = self->picked_output_color[2];

  const int index = rt_get_selected_shape_index(p);
  if(index >= 0)
  {
    if(p->rt_forms[index].algorithm == DT_IOP_RETOUCH_FILL)
    {
      p->rt_forms[index].fill_color[0] = p->fill_color[0];
      p->rt_forms[index].fill_color[1] = p->fill_color[1];
      p->rt_forms[index].fill_color[2] = p->fill_color[2];
    }
  }

  rt_display_selected_fill_color(self);

  dt_dev_add_history_item(darktable.develop, self, TRUE);
}

static void rt_copypaste_scale_callback(GtkGestureSingle *gesture,
                                        int n_press,
                                        double x,
                                        double y,
                                        dt_iop_module_t *self)
{
  if(dt_atomic_get_int(&darktable.gui->reset) != 0) return;

  GtkWidget *widget = dt_gui_get_widget(gesture);

  int scale_copied = 0;
  const int active = !gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(widget));
  dt_iop_retouch_params_t *p = self->params;
  dt_iop_retouch_gui_data_t *g = self->gui_data;

  if(widget == g->bt_copy_scale)
  {
    g->copied_scale = (active) ? p->curr_scale : -1;
  }
  else if(widget == g->bt_paste_scale)
  {
    rt_paste_forms_from_scale(p, g->copied_scale, p->curr_scale);
    rt_show_forms_for_current_scale(self);

    scale_copied = 1;
    g->copied_scale = -1;
  }

  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_copy_scale),
                               g->copied_scale >= 0);
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_paste_scale),
                               g->copied_scale >= 0);
  gtk_widget_set_sensitive(g->bt_paste_scale,
                           g->copied_scale >= 0);

  if(scale_copied) dt_dev_add_history_item(darktable.develop, self, TRUE);
}

static void _display_callback(GtkGestureSingle *gesture,
                              int n_press,
                              double x,
                              double y,
                              dt_iop_module_t *self)
{
  DT_GUARD_GUI_UPDATE();
  const dt_iop_retouch_gui_data_t *const g = self->gui_data;
  GtkWidget *const widget = dt_gui_get_widget(gesture);
  const int flag = widget == g->bt_display_wavelet_scale ? RT_DISPLAY_SCALE
                 : widget == g->bt_showmask ? RT_DISPLAY_MASK : RT_SUPPRESS;
  const int display = self->request_operation_display ^ flag;
  if(self->request_mask_display && flag != RT_SUPPRESS && (display & flag)
     && !(self->request_operation_display & RT_DISPLAY_MASK))
  {
    dt_control_log("%s", flag == RT_DISPLAY_SCALE
      ? _("cannot display scales when the blending mask is displayed")
      : _("cannot display masks when the blending mask is displayed"));
    return;
  }

  if(self->off) gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(self->off), TRUE);
  dt_iop_request_focus(self);
  if(flag == RT_DISPLAY_SCALE)
  {
    _request_scale(self, display);
    rt_show_hide_controls(self);
  }
  else
    dt_iop_request_operation_display(self, display);
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(widget), (display & flag) != 0);
}

static void _update_levels_slider(dt_iop_module_t *self)
{
  const dt_iop_retouch_params_t *const p = self->params;
  dt_iop_retouch_gui_data_t *const g = self->gui_data;
  double levels[3] = { p->preview_levels[0], p->preview_levels[1], p->preview_levels[2] };
  dtgtk_gradient_slider_multivalue_set_values(g->preview_levels_gslider, levels);
}

static void rt_develop_ui_pipe_finished_callback(gpointer instance,
                                                 dt_iop_module_t *self)
{
  dt_iop_retouch_gui_data_t *const g = self->gui_data;
  dt_iop_retouch_params_t *const p = self->params;
  dt_iop_retouch_result_t result;
  const int display = self->request_operation_display;
  if(self->enabled && dt_dev_pixelpipe_read_result(self, &result, sizeof(result)))
  {
    if(dt_iop_has_focus(self) && p->num_scales > result.scales)
      dt_control_log(_("max scale is %i for this image size"), result.scales);

    if(display & RT_AUTO_LEVELS)
    {
      dt_iop_request_operation_display(self, display & ~RT_AUTO_LEVELS);
      if(result.auto_scale > 0 && result.auto_scale == p->curr_scale)
      {
        g->levels_initialized = TRUE;
        memcpy(p->preview_levels, result.levels, sizeof(p->preview_levels));
        DT_ENTER_GUI_UPDATE();
        _update_levels_slider(self);
        DT_LEAVE_GUI_UPDATE();
        dt_dev_add_history_item(self->dev, self, TRUE);
      }
    }
  }
  gtk_widget_queue_draw(g->wd_bar);

  // the pipe's profile at this module may only now be known, or may have changed
  rt_display_selected_fill_color(self);
}

static void rt_auto_levels_callback(GtkGestureSingle *gesture,
                                    int n_press,
                                    double x,
                                    double y,
                                    dt_iop_module_t *self)
{
  DT_GUARD_GUI_UPDATE();
  if(self->off) gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(self->off), TRUE);
  dt_iop_request_focus(self);
  _request_scale(self, self->request_operation_display | RT_AUTO_LEVELS);
}

static void rt_mask_opacity_callback(GtkWidget *slider,
                                     dt_iop_module_t *self)
{
  DT_GUARD_GUI_UPDATE();

  const dt_mask_id_t shape_id = rt_get_selected_shape_id();

  if(dt_is_valid_maskid(shape_id))
  {
    const float opacity = dt_bauhaus_slider_get(slider);
    rt_masks_form_change_opacity(self, shape_id, opacity);
  }
}

void gui_post_expose(dt_iop_module_t *self,
                     cairo_t *cr,
                     const float width,
                     const float height,
                     const float pointerx,
                     const float pointery,
                     const float zoom_scale)
{
  dt_iop_retouch_gui_data_t *g = self->gui_data;

  const dt_mask_id_t shape_id = rt_get_selected_shape_id();

  if(dt_is_valid_maskid(shape_id))
  {
    DT_ENTER_GUI_UPDATE();
    dt_masks_point_group_t *grpt = rt_get_mask_point_group(self, shape_id);
    if(grpt)
      dt_bauhaus_slider_set(g->sl_mask_opacity, grpt->opacity);
    DT_LEAVE_GUI_UPDATE();
  }
}

static void rt_edit_masks_callback(GtkGestureSingle *gesture,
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

  /* for a shortcut-activated press dt_gui_current_button/state return the
   * action effect's button/state, for a real click the event's */
  const guint button = dt_gui_current_button(gesture);
  const GdkModifierType state = dt_gui_current_state(gesture);

  dt_iop_gui_blend_data_t *bd = self->blend_data;
  dt_iop_retouch_gui_data_t *g = self->gui_data;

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
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_brush), FALSE);

  if(button == GDK_BUTTON_PRIMARY)
  {
    DT_ENTER_GUI_UPDATE();

    dt_iop_color_picker_reset(self, TRUE);

    dt_masks_form_t *grp =
      dt_masks_get_from_id(darktable.develop, self->blend_params->mask_id);
    if(grp && (grp->type & DT_MASKS_GROUP) && grp->points)
    {
      const gboolean control_button_pressed =
        dt_modifier_is(state, GDK_CONTROL_MASK);

      switch(bd->masks_shown)
      {
        case DT_MASKS_EDIT_FULL:
          bd->masks_shown = control_button_pressed
            ? DT_MASKS_EDIT_RESTRICTED
            : DT_MASKS_EDIT_OFF;
          break;

        case DT_MASKS_EDIT_RESTRICTED:
          bd->masks_shown = !control_button_pressed
            ? DT_MASKS_EDIT_FULL
            : DT_MASKS_EDIT_OFF;
          break;

        default:
        case DT_MASKS_EDIT_OFF:
          bd->masks_shown = control_button_pressed
            ? DT_MASKS_EDIT_RESTRICTED
            : DT_MASKS_EDIT_FULL;
          break;
      }
    }
    else
      bd->masks_shown = DT_MASKS_EDIT_OFF;

    rt_show_forms_for_current_scale(self);

    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_edit_masks),
                                 (bd->masks_shown != DT_MASKS_EDIT_OFF)
                                 && (darktable.develop->gui_module == self));

    DT_LEAVE_GUI_UPDATE();
  }
}

static void rt_add_shape_callback(GtkGestureSingle *gesture,
                                    int n_press,
                                    double x,
                                    double y,
                                    dt_iop_module_t *self)
{
  dt_iop_retouch_gui_data_t *g = self->gui_data;

  if(dt_atomic_get_int(&darktable.gui->reset) != 0) return;

  GtkWidget *widget = dt_gui_get_widget(gesture);

  dt_iop_color_picker_reset(self, TRUE);

  const gboolean creation_continuous =
    dt_modifier_is(dt_gui_current_state(gesture), GDK_CONTROL_MASK);

  rt_add_shape(widget, creation_continuous, self);

  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_circle),
                               rt_shape_is_being_added(self, DT_MASKS_CIRCLE));
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_path),
                               rt_shape_is_being_added(self, DT_MASKS_PATH));
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_ellipse),
                               rt_shape_is_being_added(self, DT_MASKS_ELLIPSE));
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_brush),
                               rt_shape_is_being_added(self, DT_MASKS_BRUSH));
}

static void rt_select_algorithm_callback(GtkGestureSingle *gesture,
                                         int n_press,
                                         double x,
                                         double y,
                                         dt_iop_module_t *self)
{
  if(dt_atomic_get_int(&darktable.gui->reset) != 0) return;

  GtkWidget *widget = dt_gui_get_widget(gesture);

  dt_iop_retouch_params_t *p = self->params;
  dt_iop_retouch_gui_data_t *g = self->gui_data;

  dt_iop_retouch_algo_type_t new_algo = DT_IOP_RETOUCH_HEAL;

  if(widget == g->bt_blur)
    new_algo = DT_IOP_RETOUCH_BLUR;
  else if(widget == g->bt_clone)
    new_algo = DT_IOP_RETOUCH_CLONE;
  else if(widget == g->bt_heal)
    new_algo = DT_IOP_RETOUCH_HEAL;
  else if(widget == g->bt_fill)
    new_algo = DT_IOP_RETOUCH_FILL;

  // check if we have to do something
  gboolean accept = TRUE;

  const GdkModifierType state = dt_gui_current_state(gesture);

  const int index = rt_get_selected_shape_index(p);
  if(index >= 0 && dt_modifier_is(state, GDK_CONTROL_MASK))
  {
    if(new_algo != p->rt_forms[index].algorithm)
    {
      // we restrict changes to clone<->heal and blur<->fill
      if((new_algo == DT_IOP_RETOUCH_CLONE
          && p->rt_forms[index].algorithm != DT_IOP_RETOUCH_HEAL)
         || (new_algo == DT_IOP_RETOUCH_HEAL
             && p->rt_forms[index].algorithm != DT_IOP_RETOUCH_CLONE)
         || (new_algo == DT_IOP_RETOUCH_BLUR
             && p->rt_forms[index].algorithm != DT_IOP_RETOUCH_FILL)
         || (new_algo == DT_IOP_RETOUCH_FILL
             && p->rt_forms[index].algorithm != DT_IOP_RETOUCH_BLUR))
      {
        accept = FALSE;
      }
    }
  }

  if(accept)
    p->algorithm = new_algo;

  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_clone),
                               (p->algorithm == DT_IOP_RETOUCH_CLONE));
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_heal),
                               (p->algorithm == DT_IOP_RETOUCH_HEAL));
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_blur),
                               (p->algorithm == DT_IOP_RETOUCH_BLUR));
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_fill),
                               (p->algorithm == DT_IOP_RETOUCH_FILL));

  rt_show_hide_controls(self);

  if(!accept)
    return;

  if(index >= 0 && dt_modifier_is(state, GDK_CONTROL_MASK))
  {
    if(p->algorithm != p->rt_forms[index].algorithm)
    {
      p->rt_forms[index].algorithm = p->algorithm;
      dt_control_queue_redraw_center();
    }
  }
  else if(darktable.develop->form_gui->creation
          && (darktable.develop->form_gui->creation_module == self))
  {
    dt_iop_request_focus(self);

    dt_masks_type_t type = DT_MASKS_CIRCLE;
    if(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(g->bt_path)))
      type = DT_MASKS_PATH;
    else if(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(g->bt_circle)))
      type = DT_MASKS_CIRCLE;
    else if(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(g->bt_ellipse)))
      type = DT_MASKS_ELLIPSE;
    else if(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(g->bt_brush)))
      type = DT_MASKS_BRUSH;

    dt_masks_form_t *spot = NULL;
    if(p->algorithm == DT_IOP_RETOUCH_CLONE || p->algorithm == DT_IOP_RETOUCH_HEAL)
      spot = dt_masks_create(type | DT_MASKS_CLONE);
    else
      spot = dt_masks_create(type | DT_MASKS_NON_CLONE);
    dt_masks_change_form_gui(spot);
    darktable.develop->form_gui->creation_module = self;
    dt_control_queue_redraw_center();
  }

  dt_dev_add_history_item(darktable.develop, self, TRUE);

  // if we have the shift key pressed, we set it as default
  if(dt_modifier_is(state, GDK_SHIFT_MASK))
  {
    dt_conf_set_int("plugins/darkroom/retouch/default_algo", p->algorithm);
    // and we show a toat msg to confirm
    if(p->algorithm == DT_IOP_RETOUCH_CLONE)
      dt_control_log(_("default tool changed to %s"), _("cloning"));
    else if(p->algorithm == DT_IOP_RETOUCH_HEAL)
      dt_control_log(_("default tool changed to %s"), _("healing"));
    else if(p->algorithm == DT_IOP_RETOUCH_FILL)
      dt_control_log(_("default tool changed to %s"), _("fill"));
    else if(p->algorithm == DT_IOP_RETOUCH_BLUR)
      dt_control_log(_("default tool changed to %s"), _("blur"));
  }
}

void gui_changed(dt_iop_module_t *self, GtkWidget *w, void *previous)
{
  dt_iop_retouch_params_t *p = self->params;
  dt_iop_retouch_gui_data_t *g = self->gui_data;

  if(w == g->cmb_fill_mode)
  {
    DT_ENTER_GUI_UPDATE();
    rt_show_hide_controls(self);
    DT_LEAVE_GUI_UPDATE();
  }
  else
  {
    const int index = rt_get_selected_shape_index(p);
    if(index >= 0)
    {
      if(p->rt_forms[index].algorithm == DT_IOP_RETOUCH_BLUR)
      {
        p->rt_forms[index].blur_type = p->blur_type;
        p->rt_forms[index].blur_radius = p->blur_radius;
      }
      else if(p->rt_forms[index].algorithm == DT_IOP_RETOUCH_FILL)
      {
        p->rt_forms[index].fill_mode = p->fill_mode;
        p->rt_forms[index].fill_brightness = p->fill_brightness;
      }
    }
  }
}

//---------------------------------------------------------------------------------------
// GUI
//---------------------------------------------------------------------------------------

void masks_selection_changed(dt_iop_module_t *self, const int form_selected_id)
{
  dt_iop_retouch_gui_data_t *g = self->gui_data;
  if(!g) return;

  rt_shape_selection_changed(self);
}

void init(dt_iop_module_t *self)
{
  dt_iop_default_init(self);

  dt_iop_retouch_params_t *d = self->default_params;

  d->preview_levels[0] = RETOUCH_PREVIEW_LVL_MIN;
  d->preview_levels[1] = 0.f;
  d->preview_levels[2] = RETOUCH_PREVIEW_LVL_MAX;
  d->algorithm = dt_conf_get_int("plugins/darkroom/retouch/default_algo");
}

void gui_focus(dt_iop_module_t *self, const gboolean in)
{
  if(!in) dt_iop_request_operation_display(self, self->request_operation_display & ~RT_AUTO_LEVELS);
  if(self->enabled
     && !darktable.develop->full.pipe->loading)
  {
    dt_iop_retouch_gui_data_t *g = self->gui_data;

    if(in)
    {
      dt_iop_gui_blend_data_t *bd = self->blend_data;
      //only show shapes if shapes exist
      dt_masks_form_t *grp =
        dt_masks_get_from_id(darktable.develop, self->blend_params->mask_id);
      if(grp && (grp->type & DT_MASKS_GROUP) && grp->points)
      {
        // got focus, show all shapes
        if(bd->masks_shown == DT_MASKS_EDIT_OFF)
          dt_masks_set_edit_mode(self, DT_MASKS_EDIT_FULL);

        rt_show_forms_for_current_scale(self);

        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_edit_masks),
                                     (bd->masks_shown != DT_MASKS_EDIT_OFF)
                                     && (darktable.develop->gui_module == self));
      }
    }
    else
    {
      // lost focus, hide all shapes and free if some are in creation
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
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_brush), FALSE);
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_edit_masks), FALSE);

      dt_masks_set_edit_mode(self, DT_MASKS_EDIT_OFF);
    }
  }
}

void modify_roi_in(dt_iop_module_t *self, dt_dev_pixelpipe_iop_t *piece,
                   const dt_iop_roi_t *out, dt_iop_roi_t *in)
{
  // a clone can read an earlier repair outside the delivered frame. Include
  // all donor areas before decomposing the image, independent of the viewport
  const dt_develop_blend_params_t *const bp = piece->blendop_data;
  const dt_masks_form_t *const group = dt_masks_get_from_id_ext(piece->pipe->forms, bp->mask_id);
  *in = piece->plan.domain;
  if(!group || !(group->type & DT_MASKS_GROUP)) return;

  int right = in->x + in->width, bottom = in->y + in->height;
  for(const GList *it = group->points; it; it = it->next)
  {
    const dt_masks_point_group_t *const point = it->data;
    dt_masks_form_t *const form = dt_masks_get_from_id_ext(piece->pipe->forms, point->formid);
    int x, y, w, h;
    if(!form || !(form->type & DT_MASKS_CLONE)
       || !dt_masks_get_source_area(self, piece, form, &w, &h, &x, &y)) continue;
    in->x = MIN(in->x, MAX(0, (int)floorf(x * out->scale)));
    in->y = MIN(in->y, MAX(0, (int)floorf(y * out->scale)));
    right = MAX(right, (int)ceilf(MIN(x + w, piece->buf_in.width) * out->scale));
    bottom = MAX(bottom, (int)ceilf(MIN(y + h, piece->buf_in.height) * out->scale));
  }
  in->width = right - in->x;
  in->height = bottom - in->y;
}

static int _record_retouch(dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  const dt_iop_retouch_data_t *const d = piece->data;
  dt_dev_pixelpipe_record_result(piece, &d->result, sizeof(d->result));
  return 0;
}

void init_pipe(dt_iop_module_t *self,
               dt_dev_pixelpipe_t *pipe,
               dt_dev_pixelpipe_iop_t *piece)
{
  piece->data = calloc(1, sizeof(dt_iop_retouch_data_t));
  piece->readout_source = DT_DEV_READOUT_FULL;
  piece->record_readout = _record_retouch;
  piece->region = DT_DEV_REGION_WINDOW;
}

void cleanup_pipe(dt_iop_module_t *self,
                  dt_dev_pixelpipe_t *pipe,
                  dt_dev_pixelpipe_iop_t *piece)
{
  free(piece->data);
  piece->data = NULL;
}

void gui_update(dt_iop_module_t *self)
{
  dt_iop_retouch_gui_data_t *g = self->gui_data;
  dt_iop_retouch_params_t *p = self->params;

  // check if there is new or deleted forms
  rt_resynch_params(self);

  if(darktable.develop->form_gui->creation_continuous
     && darktable.develop->form_gui->creation_continuous_module == self
     && !rt_allow_create_form(self))
  {
    dt_masks_change_form_gui(NULL);
    darktable.develop->form_gui->creation_continuous = FALSE;
    darktable.develop->form_gui->creation_continuous_module = NULL;
  }

  // update clones count
  const dt_masks_form_t *grp =
    dt_masks_get_from_id(self->dev, self->blend_params->mask_id);
  guint nb = 0;
  if(grp && (grp->type & DT_MASKS_GROUP))
    nb = g_list_length(grp->points);
  gchar *str = g_strdup_printf("%u", nb);
  gtk_label_set_text(g->label_form, str);
  g_free(str);

  // update wavelet decompose labels
  rt_update_wd_bar_labels(p, g);

  // update selected shape label
  rt_display_selected_shapes_lbl(g);

  // show the shapes for the current scale
  rt_show_forms_for_current_scale(self);

  // update algorithm toolbar
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_clone),
                               p->algorithm == DT_IOP_RETOUCH_CLONE);
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_blur),
                               p->algorithm == DT_IOP_RETOUCH_BLUR);
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_heal),
                               p->algorithm == DT_IOP_RETOUCH_HEAL);
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_fill),
                               p->algorithm == DT_IOP_RETOUCH_FILL);

  // update shapes toolbar
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_circle),
                               rt_shape_is_being_added(self, DT_MASKS_CIRCLE));
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_path),
                               rt_shape_is_being_added(self, DT_MASKS_PATH));
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_ellipse),
                               rt_shape_is_being_added(self, DT_MASKS_ELLIPSE));
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_brush),
                               rt_shape_is_being_added(self, DT_MASKS_BRUSH));

  // update masks related buttons
  const int display = self->request_operation_display;
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_showmask), (display & RT_DISPLAY_MASK) != 0);
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_suppress), (display & RT_SUPPRESS) != 0);

  // update the rest of the fields
  gtk_widget_queue_draw(GTK_WIDGET(g->wd_bar));

  dt_bauhaus_combobox_set(g->cmb_blur_type, p->blur_type);
  dt_bauhaus_slider_set(g->sl_blur_radius, p->blur_radius);
  dt_bauhaus_slider_set(g->sl_fill_brightness, p->fill_brightness);
  dt_bauhaus_combobox_set(g->cmb_fill_mode, p->fill_mode);

  rt_display_selected_fill_color(self);

  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_display_wavelet_scale),
                               (display & RT_DISPLAY_SCALE) != 0);
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_copy_scale),
                               g->copied_scale >= 0);
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->bt_paste_scale),
                               g->copied_scale >= 0);
  gtk_widget_set_sensitive(g->bt_paste_scale,
                           g->copied_scale >= 0);

  // show/hide some fields
  rt_show_hide_controls(self);

  // update edit shapes status
  dt_iop_gui_blend_data_t *bd = self->blend_data;
  if(darktable.develop->history_updating)
    bd->masks_shown = DT_MASKS_EDIT_OFF;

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

  _update_levels_slider(self);
}

void change_image(dt_iop_module_t *self)
{
  dt_iop_retouch_gui_data_t *g = self->gui_data;
  if(g)
  {
    g->copied_scale = -1;
    dt_iop_request_operation_display(self, 0);
    g->levels_initialized = FALSE;
    g->is_dragging = 0;
    g->wdbar_mouse_x = g->wdbar_mouse_y = -1;
    g->curr_scale = -1;
    g->lower_cursor = g->upper_cursor = FALSE;
    g->lower_margin = g->upper_margin = FALSE;
  }
}

void gui_init(dt_iop_module_t *self)
{
  dt_iop_retouch_gui_data_t *g = IOP_GUI_ALLOC(retouch);
  const dt_iop_retouch_params_t *const p = self->default_params;

  change_image(self);

  // shapes toolbar
  g->label_form = GTK_LABEL(gtk_label_new("-1"));
  GtkWidget *hbox_shapes = dt_gui_hbox(dt_ui_label_new(_("shapes:")), g->label_form);
  gtk_widget_set_tooltip_text
    (hbox_shapes,
     _("to add a shape select an algorithm and a shape type and click on the image.\n"
       "shapes are added to the current scale"));

  g->bt_edit_masks = dt_iop_togglebutton_new
    (self, N_("editing"),
     N_("show and edit shapes on the current scale"),
     N_("show and edit shapes in restricted mode"),
     G_CALLBACK(rt_edit_masks_callback), TRUE, 0, 0,
     dtgtk_cairo_paint_masks_eye, hbox_shapes);

  g->bt_brush = dt_iop_togglebutton_new
    (self, N_("shapes"),
     N_("add brush"), N_("add multiple brush strokes"),
     G_CALLBACK(rt_add_shape_callback), TRUE, 0, 0,
     dtgtk_cairo_paint_masks_brush, hbox_shapes);

  g->bt_path = dt_iop_togglebutton_new
    (self, N_("shapes"), N_("add path"), N_("add multiple paths"),
     G_CALLBACK(rt_add_shape_callback), TRUE, 0, 0,
     dtgtk_cairo_paint_masks_path, hbox_shapes);

  g->bt_ellipse = dt_iop_togglebutton_new
    (self, N_("shapes"), N_("add ellipse"), N_("add multiple ellipses"),
     G_CALLBACK(rt_add_shape_callback), TRUE, 0, 0,
     dtgtk_cairo_paint_masks_ellipse, hbox_shapes);

  g->bt_circle = dt_iop_togglebutton_new
    (self, N_("shapes"), N_("add circle"), N_("add multiple circles"),
     G_CALLBACK(rt_add_shape_callback), TRUE, 0, 0,
     dtgtk_cairo_paint_masks_circle, hbox_shapes);

  // algorithm toolbar
  GtkWidget *hbox_algo = dt_gui_hbox(dt_ui_label_new(_("algorithms:")));

  g->bt_blur = dt_iop_togglebutton_new(
      self, N_("tools"), N_("activate blur tool"), NULL,
      G_CALLBACK(rt_select_algorithm_callback),
      TRUE, 0, 0, dtgtk_cairo_paint_tool_blur, hbox_algo);

  g->bt_fill = dt_iop_togglebutton_new(
      self, N_("tools"), N_("activate fill tool"), NULL,
      G_CALLBACK(rt_select_algorithm_callback),
      TRUE, 0, 0, dtgtk_cairo_paint_tool_fill, hbox_algo);

  g->bt_clone = dt_iop_togglebutton_new(
      self, N_("tools"), N_("activate cloning tool"), NULL,
      G_CALLBACK(rt_select_algorithm_callback),
      TRUE, 0, 0, dtgtk_cairo_paint_tool_clone, hbox_algo);

  g->bt_heal = dt_iop_togglebutton_new(
      self, N_("tools"), N_("activate healing tool"), NULL,
      G_CALLBACK(rt_select_algorithm_callback),
      TRUE, 0, 0, dtgtk_cairo_paint_tool_heal, hbox_algo);

  // overwrite tooltip ourself to handle shift+click
  gchar b[1000];
  gchar *c = _("ctrl+click to change tool for current form");
  gchar *s = _("shift+click to set the tool as default");
  gtk_widget_set_tooltip_text(g->bt_blur , dt_buf_printf(b, "%s\n%s\n%s", _("activate blur tool"), c, s));
  gtk_widget_set_tooltip_text(g->bt_fill , dt_buf_printf(b, "%s\n%s\n%s", _("activate fill tool"), c, s));
  gtk_widget_set_tooltip_text(g->bt_clone, dt_buf_printf(b, "%s\n%s\n%s", _("activate cloning tool"), c, s));
  gtk_widget_set_tooltip_text(g->bt_heal , dt_buf_printf(b, "%s\n%s\n%s", _("activate healing tool"), c, s));

  // wavelet decompose bar labels
  GtkWidget *grid_wd_labels = gtk_grid_new();
  gtk_grid_set_column_homogeneous(GTK_GRID(grid_wd_labels), FALSE);

  gtk_grid_attach(GTK_GRID(grid_wd_labels),
                  dt_ui_label_new(_("scales:")), 0, 0, 1, 1);
  g->lbl_num_scales = GTK_LABEL(dt_ui_label_new(NULL));
  gtk_label_set_width_chars(g->lbl_num_scales, 2);
  gtk_grid_attach(GTK_GRID(grid_wd_labels),
                  GTK_WIDGET(g->lbl_num_scales), 1, 0, 1, 1);

  gtk_grid_attach(GTK_GRID(grid_wd_labels),
                  dt_ui_label_new(_("current:")), 0, 1, 1, 1);
  g->lbl_curr_scale = GTK_LABEL(dt_ui_label_new(NULL));
  gtk_label_set_width_chars(g->lbl_curr_scale, 2);
  gtk_grid_attach(GTK_GRID(grid_wd_labels),
                  GTK_WIDGET(g->lbl_curr_scale), 1, 1, 1, 1);

  gtk_grid_attach(GTK_GRID(grid_wd_labels),
                  dt_ui_label_new(_("merge from:")), 0, 2, 1, 1);
  g->lbl_merge_from_scale = GTK_LABEL(dt_ui_label_new(NULL));
  gtk_label_set_width_chars(g->lbl_merge_from_scale, 2);
  gtk_grid_attach(GTK_GRID(grid_wd_labels),
                  GTK_WIDGET(g->lbl_merge_from_scale), 1, 2, 1, 1);

  // wavelet decompose bar
  g->wd_bar = gtk_drawing_area_new();

  gtk_widget_set_tooltip_text
    (g->wd_bar,
     _("top slider adjusts where the merge scales start\n"
       "bottom slider adjusts the number of scales\n"
       "dot indicates the current scale\n"
       "top line indicates that the scale is visible at current zoom level\n"
       "bottom line indicates that the scale has shapes on it"));

  g_signal_connect(G_OBJECT(g->wd_bar), "draw",
                   G_CALLBACK(rt_wdbar_draw), self);
  dt_gui_connect_click(g->wd_bar, rt_wdbar_button_press, rt_wdbar_button_release, self);
  dt_gui_connect_motion(g->wd_bar, rt_wdbar_motion_notify, NULL, rt_wdbar_leave_notify, self);
  dt_gui_connect_scroll(g->wd_bar, GTK_EVENT_CONTROLLER_SCROLL_BOTH_AXES
                                   | GTK_EVENT_CONTROLLER_SCROLL_DISCRETE,
                        rt_wdbar_scrolled, self);
  gtk_widget_set_size_request(g->wd_bar, -1, DT_PIXEL_APPLY_DPI(40));

  // toolbar display current scale / cut&paste / suppress&display masks

  // display & suppress masks
  GtkWidget *scale_end = dt_gui_hbox();
  g->bt_showmask = dt_iop_togglebutton_new
    (self, N_("editing"), N_("display masks"), NULL,
     G_CALLBACK(_display_callback), TRUE, 0, 0,
     dtgtk_cairo_paint_showmask, scale_end);
  dt_gui_add_class(g->bt_showmask, "dt_transparent_background");

  g->bt_suppress = dt_iop_togglebutton_new
    (self, N_("editing"), N_("temporarily switch off shapes"), NULL,
     G_CALLBACK(_display_callback), TRUE, 0, 0,
     dtgtk_cairo_paint_eye_toggle, scale_end);
  dt_gui_add_class(g->bt_suppress, "dt_transparent_background");

  // copy/paste shapes
  GtkWidget *scale_middle = dt_gui_hbox();
  g->bt_paste_scale = dt_iop_togglebutton_new
    (self, N_("editing"), N_("paste cut shapes to current scale"), NULL,
     G_CALLBACK(rt_copypaste_scale_callback), TRUE, 0, 0,
     dtgtk_cairo_paint_paste_forms, scale_middle);

  g->bt_copy_scale = dt_iop_togglebutton_new
    (self, N_("editing"), N_("cut shapes from current scale"), NULL,
     G_CALLBACK(rt_copypaste_scale_callback), TRUE, 0, 0,
     dtgtk_cairo_paint_cut_forms, scale_middle);

  // display final image/current scale
  GtkWidget *scale_start = dt_gui_hbox();
  g->bt_display_wavelet_scale = dt_iop_togglebutton_new
    (self, N_("editing"), N_("display wavelet scale"), NULL,
     G_CALLBACK(_display_callback), TRUE, 0, 0,
     dtgtk_cairo_paint_display_wavelet_scale, scale_start);
  dt_gui_add_class(g->bt_display_wavelet_scale, "dt_transparent_background");

  // preview single scale
  // gradient slider
  #define NEUTRAL_GRAY 0.5
  static const GdkRGBA _gradient_L[]
      = { { 0, 0, 0, 1.0 }, { NEUTRAL_GRAY, NEUTRAL_GRAY, NEUTRAL_GRAY, 1.0 } };
  GtkDarktableGradientSlider *gslider = g->preview_levels_gslider =
    DTGTK_GRADIENT_SLIDER_MULTIVALUE
    (dtgtk_gradient_slider_multivalue_new_with_color_and_name
     (_gradient_L[0], _gradient_L[1], 3, "preview-levels"));
  gtk_widget_set_tooltip_text(GTK_WIDGET(gslider), _("adjust preview levels"));
  dtgtk_gradient_slider_multivalue_set_marker(gslider, GRADIENT_SLIDER_MARKER_LOWER_OPEN_BIG, 0);
  dtgtk_gradient_slider_multivalue_set_marker(gslider, GRADIENT_SLIDER_MARKER_LOWER_FILLED_BIG, 1);
  dtgtk_gradient_slider_multivalue_set_marker(gslider, GRADIENT_SLIDER_MARKER_LOWER_OPEN_BIG, 2);
  (gslider)->scale_callback = rt_gslider_scale_callback;
  double vdefault[3] = {RETOUCH_PREVIEW_LVL_MIN,
                        (RETOUCH_PREVIEW_LVL_MIN + RETOUCH_PREVIEW_LVL_MAX) / 2.0,
                        RETOUCH_PREVIEW_LVL_MAX};
  dtgtk_gradient_slider_multivalue_set_values(gslider, vdefault);
  dtgtk_gradient_slider_multivalue_set_resetvalues(gslider, vdefault);
  (gslider)->markers_type = PROPORTIONAL_MARKERS;
  (gslider)->min_spacing = 0.05;
  g_signal_connect(G_OBJECT(gslider), "value-changed",
                   G_CALLBACK(rt_gslider_changed), self);

  // auto-levels button
  g->bt_auto_levels = dt_iop_togglebutton_new
    (self, N_("editing"), N_("auto levels"), NULL,
     G_CALLBACK(rt_auto_levels_callback), TRUE, 0, 0,
     dtgtk_cairo_paint_auto_levels, NULL);

  g->vbox_preview_scale = dt_gui_vbox(dt_ui_section_label_new(C_("section", "preview single scale")),
                                      dt_gui_hbox(dt_gui_expand(gslider), g->bt_auto_levels));

  // shapes selected (label)
  GtkWidget *label1 = gtk_label_new(_("shape selected:"));
  gtk_label_set_ellipsize(GTK_LABEL(label1), PANGO_ELLIPSIZE_START);
  g->label_form_selected = GTK_LABEL(gtk_label_new("-1"));
  GtkWidget *hbox_shape_sel = dt_gui_hbox(label1, g->label_form_selected);
  gtk_widget_set_tooltip_text
    (hbox_shape_sel,
     _("click on a shape to select it,\nto unselect click on an empty space"));

  // fill properties
  g->vbox_fill = self->widget = dt_gui_vbox();

  g->cmb_fill_mode = dt_bauhaus_combobox_from_params(self, "fill_mode");
  gtk_widget_set_tooltip_text
    (g->cmb_fill_mode, _("erase the detail or fills with chosen color"));

  // color for fill algorithm
  GdkRGBA color
      = (GdkRGBA){.red   = p->fill_color[0],
                  .green = p->fill_color[1],
                  .blue  = p->fill_color[2],
                  .alpha = 1.0 };

  g->colorpick = gtk_color_button_new_with_rgba(&color);
  gtk_color_chooser_set_use_alpha(GTK_COLOR_CHOOSER(g->colorpick), FALSE);
  gtk_color_button_set_title(GTK_COLOR_BUTTON(g->colorpick), _("select fill color"));
  gtk_widget_set_tooltip_text(g->colorpick, _("select fill color"));
  g_signal_connect(G_OBJECT(g->colorpick), "color-set",
                   G_CALLBACK(rt_colorpick_color_set_callback), self);

  g->colorpicker = dt_color_picker_new
    (self,
     DT_COLOR_PICKER_POINT | DT_COLOR_PICKER_IO,
     NULL);
  gtk_widget_set_tooltip_text(g->colorpicker, _("pick fill color from image"));
  dt_action_define_iop(self, NULL, N_("pick fill color"),
                       g->colorpicker, &dt_action_def_color_picker);

  g->hbox_color_pick = dt_gui_hbox(dt_ui_label_new(_("fill color: ")),
                                   dt_gui_expand(g->colorpick), g->colorpicker);
  dt_gui_box_add(g->vbox_fill, g->hbox_color_pick);

  g->sl_fill_brightness = dt_bauhaus_slider_from_params(self, "fill_brightness");
  dt_bauhaus_slider_set_digits(g->sl_fill_brightness, 4);
  dt_bauhaus_slider_set_format(g->sl_fill_brightness, "%");
  gtk_widget_set_tooltip_text
    (g->sl_fill_brightness,
     _("adjusts color brightness to fine-tune it. works with erase as well"));

  // blur properties
  g->vbox_blur = self->widget = dt_gui_vbox();

  g->cmb_blur_type = dt_bauhaus_combobox_from_params(self, "blur_type");
  gtk_widget_set_tooltip_text(g->cmb_blur_type, _("type for the blur algorithm"));

  g->sl_blur_radius = dt_bauhaus_slider_from_params(self, "blur_radius");
  dt_bauhaus_slider_set_format(g->sl_blur_radius, _(" px"));
  gtk_widget_set_tooltip_text(g->sl_blur_radius, _("radius of the selected blur type"));

  // mask opacity
  g->sl_mask_opacity = dt_bauhaus_slider_new_with_range(self, 0.0, 1.0, 0, 1., 3);
  dt_bauhaus_widget_set_label(g->sl_mask_opacity, NULL, N_("mask opacity"));
  dt_bauhaus_slider_set_format(g->sl_mask_opacity, "%");
  gtk_widget_set_tooltip_text(g->sl_mask_opacity,
                              _("set the opacity on the selected shape"));
  g_signal_connect(G_OBJECT(g->sl_mask_opacity), "value-changed",
                   G_CALLBACK(rt_mask_opacity_callback), self);

  // start building top level widget
  self->widget = dt_gui_vbox
    (dt_ui_section_label_new(C_("section", "retouch tools")),
     hbox_shapes, hbox_algo,
     dt_ui_section_label_new(C_("section", "wavelet decompose")),
     grid_wd_labels, g->wd_bar,
     dt_gui_hbox(scale_start, dt_gui_expand(scale_middle), dt_gui_expand(scale_end)),
     g->vbox_preview_scale,
     dt_ui_section_label_new(C_("section", "shapes")),
     hbox_shape_sel, g->vbox_blur, g->vbox_fill, g->sl_mask_opacity);

  DT_CONTROL_SIGNAL_HANDLE(DT_SIGNAL_DEVELOP_UI_PIPE_FINISHED, rt_develop_ui_pipe_finished_callback);
}

void gui_reset(dt_iop_module_t *self)
{
  dt_iop_request_operation_display(self, self->request_operation_display & ~RT_AUTO_LEVELS);
  // hide the previous masks
  dt_masks_reset_form_gui();
  // set the algo to the default one
  dt_iop_retouch_params_t *p = self->params;
  p->algorithm = dt_conf_get_int("plugins/darkroom/retouch/default_algo");
}

void reload_defaults(dt_iop_module_t *self)
{
  // set the algo to the default one
  dt_iop_retouch_params_t *p = self->default_params;
  p->algorithm = dt_conf_get_int("plugins/darkroom/retouch/default_algo");
}

static void rt_intersect_2_rois(dt_iop_roi_t *const roi_1,
                                const dt_iop_roi_t *const roi_2,
                                const int dx,
                                const int dy,
                                const int padding,
                                dt_iop_roi_t *roi_dest)
{
  const int x_from = MAX(MAX((roi_1->x + 1 - padding),
                             roi_2->x),
                         (roi_2->x + dx));
  const int x_to
      = MIN(MIN((roi_1->x + roi_1->width + 1 + padding),
                roi_2->x + roi_2->width),
            (roi_2->x + roi_2->width + dx));

  const int y_from = MAX(MAX((roi_1->y + 1 - padding),
                             roi_2->y),
                         (roi_2->y + dy));
  const int y_to = MIN(MIN((roi_1->y + roi_1->height + 1 + padding),
                           (roi_2->y + roi_2->height)),
                       (roi_2->y + roi_2->height + dy));

  roi_dest->x = x_from;
  roi_dest->y = y_from;
  roi_dest->width = x_to - x_from;
  roi_dest->height = y_to - y_from;
}

// opacity-weighted centroid (center of mass) of a single-channel mask, in
// roi_mask_scaled-local coords. The centroid is rotation-invariant, which is why
// it -- not the bounding-box center -- is used as the rotation pivot: it stays
// put as the source is rotated, matching the overlay which pivots about the same
// (area) centroid (see _path_centroid / _brush_centroid).
static void rt_mask_centroid(const float *const mask_scaled,
                             const dt_iop_roi_t *const roi_mask_scaled,
                             float *const cx,
                             float *const cy)
{
  const int w = roi_mask_scaled->width;
  const int h = roi_mask_scaled->height;
  double sx = 0.0, sy = 0.0, sw = 0.0;

  for(int y = 0; y < h; y++)
  {
    const float *const m = mask_scaled + (size_t)y * w;
    for(int x = 0; x < w; x++)
    {
      const float v = m[x];
      sx += (double)v * x;
      sy += (double)v * y;
      sw += v;
    }
  }

  if(sw > 1e-6)
  {
    *cx = (float)(sx / sw);
    *cy = (float)(sy / sw);
  }
  else
  {
    *cx = w * 0.5f;
    *cy = h * 0.5f;
  }
}

// Return TRUE in case of an error
static gboolean rt_build_scaled_mask(const dt_dev_pixelpipe_iop_t *piece,
                                 dt_masks_form_t *form,
                                 dt_iop_roi_t *const roi_mask,
                                 dt_halide_buffer_t **coverage,
                                 dt_iop_roi_t *roi_mask_scaled,
                                 const dt_iop_roi_t *const roi_in,
                                 const int dx,
                                 const int dy,
                                 const int algo,
                                 size_t *const count)
{
  float *mask_tmp = NULL;

  const int padding = (algo == DT_IOP_RETOUCH_HEAL) ? 1 : 0;
  gboolean error = FALSE;
  *roi_mask_scaled = *roi_mask;

  roi_mask_scaled->x = roi_mask->x * roi_in->scale;
  roi_mask_scaled->y = roi_mask->y * roi_in->scale;
  roi_mask_scaled->width = ((roi_mask->width * roi_in->scale) + .5f);
  roi_mask_scaled->height = ((roi_mask->height * roi_in->scale) + .5f);
  roi_mask_scaled->scale = roi_in->scale;

  rt_intersect_2_rois(roi_mask_scaled, roi_in, dx, dy, padding, roi_mask_scaled);
  if(roi_mask_scaled->width <= 2 || roi_mask_scaled->height <= 2) return FALSE;

  *coverage = dt_masks_get_repair(piece, form->formid, roi_mask_scaled, count);
  if(*coverage) return FALSE;

  float *mask = NULL;
  dt_masks_get_mask(piece->module, piece, form, &mask,
                    &roi_mask->width, &roi_mask->height, &roi_mask->x, &roi_mask->y);
  if(!mask) return FALSE;

  const int x_to = roi_mask_scaled->width + roi_mask_scaled->x;
  const int y_to = roi_mask_scaled->height + roi_mask_scaled->y;

  mask_tmp = dt_alloc_align_float((size_t)roi_mask_scaled->width * roi_mask_scaled->height);
  if(mask_tmp == NULL)
  {
    error = TRUE;
    dt_print(DT_DEBUG_ALWAYS, "[retouch] rt_build_scaled_mask: error allocating memory");
    goto cleanup;
  }
  dt_iop_image_fill(mask_tmp, 0.0f, roi_mask_scaled->width, roi_mask_scaled->height, 1);

  size_t nmask = 0;
  DT_OMP_FOR(reduction(+:nmask))
  for(int yy = roi_mask_scaled->y; yy < y_to; yy++)
  {
    const int mask_index = ((int)(yy / roi_in->scale)) - roi_mask->y;
    if(mask_index < 0 || mask_index >= roi_mask->height) continue;

    const int mask_scaled_index = (yy - roi_mask_scaled->y) * roi_mask_scaled->width;

    const float *m = mask + mask_index * roi_mask->width;
    float *ms = mask_tmp + mask_scaled_index;

    for(int xx = roi_mask_scaled->x; xx < x_to; xx++, ms++)
    {
      const int mx = ((int)(xx / roi_in->scale)) - roi_mask->x;
      if(mx < 0 || mx >= roi_mask->width) continue;

      *ms = m[mx];
      nmask += m[mx] != 0.f;
    }
  }
  *count = nmask;
  *coverage = dt_masks_bind_repair(piece, form->formid, roi_mask_scaled, mask_tmp, nmask);

cleanup:
  dt_free_align(mask);
  return error;
}

static int _convert(const dt_dev_pixelpipe_iop_t *piece, const dt_iop_order_iccprofile_info_t *profile,
                    const dt_halide_backend_t *backend,
                    halide_buffer_t *input, halide_buffer_t *output, const gboolean to_lab,
                    const gboolean preview)
{
  if(!profile)
    return to_lab ? backend->rgb_to_lab(input, DT_HALIDE_MATRIX(sRGB_to_xyz_transposed), output)
                  : backend->lab_to_rgb(input, DT_HALIDE_MATRIX(xyz_to_srgb_transposed), output);

  // preview levels use the stored curves even when the working space has an HDR transfer
  const dt_halide_call_t call = { backend, input, output, .profile_tables = &piece->pipe->profile_tables };
  return preview ? dt_halide_lab_curves(&call, profile, to_lab) : dt_halide_lab(&call, profile, to_lab);
}

static int _preview_levels(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_backend_t *backend,
                           halide_buffer_t *layer, halide_buffer_t *lab, halide_buffer_t *adjusted)
{
  dt_iop_retouch_data_t *const d = piece->data;
  const float *levels = d->params.preview_levels;
  if(!d->result.auto_scale && _neutral_levels(levels)) return 0;

  const dt_iop_order_iccprofile_info_t *const profile = dt_ioppr_get_pipe_work_profile_info(piece->pipe);
  int err = _convert(piece, profile, backend, layer, lab, TRUE, TRUE);
  if(err) return err;

  if(d->result.auto_scale)
  {
    halide_dimension_t dim = { 0, 3, 1, 0 };
    halide_buffer_t stats = { .host = (uint8_t *)d->result.levels, .dimensions = 1, .dim = &dim,
                              .type = { .code = halide_type_float, .bits = 32 } };
    err = backend->retouch_measure(lab, &stats);
    err = dt_halide_readback(err, &stats);
    if(err) return err;
    _clamp_levels(d->result.levels);
    levels = d->result.levels;
  }

  if(_neutral_levels(levels)) return 0;
  const float delta = (levels[2] - levels[0]) * .5f;
  const float gamma = powf(10.f, (levels[1] - (levels[0] + delta)) / delta);
  err = backend->retouch_levels(lab, levels[0], levels[2], gamma, adjusted);
  if(!err) err = _convert(piece, profile, backend, adjusted, layer, FALSE, TRUE);
  return err;
}

static int _blur(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_backend_t *backend,
                 const dt_iop_retouch_form_data_t *form, const dt_iop_roi_t *roi,
                 halide_buffer_t *layer, halide_buffer_t *scratch, halide_buffer_t *patch)
{
  const float sigma = form->blur_radius * roi->scale / piece->iscale;
  if(form->blur_type == DT_IOP_RETOUCH_BLUR_GAUSSIAN)
  {
    const dt_halide_gaussian_t g = dt_halide_gaussian(sigma, DT_IOP_GAUSSIAN_ZERO);
    return backend->retouch_gaussian(layer, DT_HALIDE_GAUSSIAN(g), patch);
  }

  const dt_iop_order_iccprofile_info_t *const profile = dt_ioppr_get_pipe_work_profile_info(piece->pipe);
  dt_bilateral_t grid;
  dt_bilateral_grid_size(&grid, roi->width, roi->height, 100.f, sigma, 100.f);
  int err = _convert(piece, profile, backend, layer, patch, TRUE, FALSE);
  // the fixed sRGB matrix fallback clears alpha, the working-profile transform preserves it
  if(!err)
    err = backend->bilateral_grid(patch, grid.size_x, grid.size_y, grid.size_z,
                                     grid.sigma_s, grid.sigma_s_inv, grid.sigma_r_inv,
                                     .04f * grid.sigma_r, !profile, scratch);
  if(!err) err = _convert(piece, profile, backend, scratch, patch, FALSE, FALSE);
  return err;
}

static int _heal(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_backend_t *backend,
                 const dt_iop_roi_t *roi, halide_buffer_t *layer, halide_buffer_t *source,
                 halide_buffer_t *mask, const size_t nmask, halide_buffer_t *patch)
{
  const dt_iop_retouch_data_t *const d = piece->data;
  const float weight = (2.f - 1.f / (.1575f * sqrtf(nmask) + .8f)) * .25f;
  const float epsilon = .1f / 255.f;
  const float threshold = epsilon * epsilon * weight * weight;
  const int iterations = d->params.max_heal_iter;
  // the host check only stops submitting work. Groups of sqrt(n) bound both
  // the number of checks and the number of steps after convergence by sqrt(n)
  const int interval = dt_halide_on_device(backend) ? (int)ceilf(sqrtf(MAX(1, iterations))) : 1;
  float error[2];
  halide_buffer_t residual[2];
  for(int k = 0; k < 2; k++)
    residual[k] = (halide_buffer_t){ .host = (uint8_t *)&error[k], .type = { .code = halide_type_float, .bits = 32 } };
  dt_halide_buffer_t *const diff[] = { dt_halide_alloc(backend, roi), dt_halide_alloc(backend, roi) };
  int err = halide_error_code_out_of_memory;
  if(!diff[0] || !diff[1]) goto cleanup;

  int current = 0;
  err = backend->retouch_combine(layer, source, -1.f, &diff[current]->buffer);
  for(int i = 0; !err && i < iterations; ++i)
  {
    if(dt_dev_piece_shutdown(piece, TRUE))
    {
      err = halide_error_code_generic_error;
      break;
    }
    halide_buffer_t *const src = &diff[current]->buffer;
    halide_buffer_t *const dst = &diff[1 - current]->buffer;
    halide_buffer_t *const next = &residual[1 - current];
    err = i % interval == 0
      ? backend->retouch_heal(src, mask, weight, dst, next)
      : backend->retouch_heal_next(src, mask, weight, &residual[current], threshold, dst, next);
    current = 1 - current;
    if(!err && i + 1 < iterations && (i + 1) % interval == 0)
    {
      err = halide_copy_to_host(NULL, next);
      if(!err && error[current] < threshold) break;
    }
  }
  if(!err) err = backend->retouch_combine(source, &diff[current]->buffer, 1.f, patch);

cleanup:
  for(int k = 0; k < 2; k++) halide_device_free(NULL, &residual[k]);
  dt_halide_free(diff[0]);
  dt_halide_free(diff[1]);
  return err;
}

static int _repair(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_backend_t *backend,
                   halide_buffer_t *layer, const dt_iop_retouch_form_data_t *form,
                   const dt_iop_roi_t *roi, dt_halide_buffer_t *coverage, const size_t count, const int dx,
                   const int dy, const float angle, const float opacity, const gboolean display)
{
  const gboolean fill = form->algorithm == DT_IOP_RETOUCH_FILL;
  const gboolean blur = form->algorithm == DT_IOP_RETOUCH_BLUR;
  const gboolean copy = !fill && (!blur || fabsf(form->blur_radius) > .1f);

  dt_halide_buffer_t *const src = copy ? dt_halide_alloc(backend, roi) : NULL;
  dt_halide_buffer_t *const dst = dt_halide_alloc(backend, roi);
  int err = halide_error_code_out_of_memory;
  if(!dst || (copy && !src)) goto cleanup;

  halide_buffer_t *patch = copy ? &src->buffer : layer;
  halide_buffer_t *result = &dst->buffer;
  float color[3] = { 0.f };
  err = 0;
  if(fill)
  {
    for(int c = 0; c < 3; ++c)
      color[c] = form->fill_brightness
                 + (form->fill_mode == DT_IOP_RETOUCH_FILL_COLOR ? form->fill_color[c] : 0.f);
  }
  else if(blur)
  {
    if(copy) err = _blur(piece, backend, form, roi, layer, result, patch);
  }
  else
  {
    if(feqf(angle, 0.f, .01f))
      err = backend->copy_window(layer, -dx, -dy, patch);
    else
    {
      float cx, cy;
      rt_mask_centroid(coverage->storage, roi, &cx, &cy);
      cx += roi->x - layer->dim[0].min - dx;
      cy += roi->y - layer->dim[1].min - dy;
      err = backend->retouch_rotate(layer, dx, dy, cx, cy, cosf(angle), sinf(angle), patch);
    }
    if(!err && form->algorithm == DT_IOP_RETOUCH_HEAL)
    {
      err = _heal(piece, backend, roi, layer, patch, &coverage->buffer, count, result);
      patch = &dst->buffer;
      result = &src->buffer;
    }
  }

  // finish reading the source before writing any part of an overlapping destination
  if(!err)
    err = backend->retouch_mix(layer, patch, &coverage->buffer, opacity, display, fill,
                                DT_HALIDE_RGB(color), result);
  if(!err) err = backend->retouch_stamp(result, layer);

cleanup:
  dt_halide_free(src);
  dt_halide_free(dst);
  return err;
}

static gboolean _display_layer(const dt_dev_pixelpipe_iop_t *piece)
{
  return (piece->plan.display & (RT_DISPLAY_SCALE | RT_DISPLAY_MASK)) != 0;
}

static int _process_forms(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_backend_t *backend,
                          const dt_iop_roi_t *roi, halide_buffer_t *layer, const int scale,
                          const int preview)
{
  if(piece->plan.display & RT_SUPPRESS) return 0;
  const dt_iop_retouch_data_t *const d = piece->data;
  const dt_iop_retouch_params_t *const p = &d->params;
  const dt_develop_blend_params_t *const bp = piece->blendop_data;
  const dt_masks_form_t *const group = dt_masks_get_from_id_ext(piece->pipe->forms, bp->mask_id);
  if(!group || !(group->type & DT_MASKS_GROUP)) return 0;

  // clamping the number of scales moves the residual but its forms keep their original index
  const int index = !preview && scale == d->result.scales + 1 ? p->num_scales + 1 : scale;
  const gboolean display = _display_layer(piece) && scale == p->curr_scale;
  for(const GList *it = group->points; it; it = it->next)
  {
    const dt_masks_point_group_t *const point = it->data;
    if(!point || !dt_is_valid_maskid(point->formid)) continue;
    const int i = rt_get_index_from_formid(p, point->formid);
    if(i < 0 || p->rt_forms[i].scale != index) continue;

    const dt_iop_retouch_form_data_t *const edit = &p->rt_forms[i];
    if(edit->algorithm == DT_IOP_RETOUCH_NONE) continue;
    dt_masks_form_t *const form = dt_masks_get_from_id_ext(piece->pipe->forms, point->formid);
    dt_iop_roi_t bounds;
    if(!form || !rt_masks_form_is_in_roi(piece->module, piece, form, roi, roi, &bounds)) continue;
    if(dt_dev_piece_shutdown(piece, TRUE)) return halide_error_code_generic_error;

    float dx = 0.f, dy = 0.f, angle = 0.f;
    if(edit->algorithm != DT_IOP_RETOUCH_BLUR && edit->algorithm != DT_IOP_RETOUCH_FILL)
    {
      if(!rt_masks_get_transform_to_destination(piece->module, piece, roi, form, &dx, &dy, &angle,
                                                edit->distort_mode)
         || (dx == 0.f && dy == 0.f))
        continue;
    }

    dt_iop_roi_t window;
    dt_halide_buffer_t *coverage = NULL;
    size_t count = 0;
    if(rt_build_scaled_mask(piece, form, &bounds, &coverage, &window, roi, dx, dy, edit->algorithm, &count))
      return halide_error_code_out_of_memory;
    const int err = count ? _repair(piece, backend, layer, edit, &window, coverage, count,
                                    dx, dy, angle, point->opacity, display) : 0;
    dt_halide_free(coverage);
    if(err) return err;
  }
  return 0;
}

// the old low-pass buffer is free once a scale has been split
static int _accumulate(const dt_halide_backend_t *backend, halide_buffer_t **sum,
                       halide_buffer_t **detail, halide_buffer_t **low, const gboolean first)
{
  if(!first)
  {
    const int err = backend->retouch_combine(*sum, *detail, 1.f, *low);
    if(err) return err;
  }
  halide_buffer_t **const result = first ? detail : low;
  halide_buffer_t *const spare = *sum;
  *sum = *result;
  *result = spare;
  return 0;
}

// a detail layer narrower than a sample has zero support at this zoom
static int _wavelet_step(const int scale, const float zoom)
{
  return (int)((1 << (scale - 1)) * zoom);
}

static int _decompose(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_backend_t *backend,
                      const dt_iop_roi_t *roi, halide_buffer_t **buffers, const int preview,
                      halide_buffer_t **image)
{
  const dt_iop_retouch_data_t *const d = piece->data;
  const int scales = d->result.scales;
  const int merge = d->params.merge_from_scale;
  halide_buffer_t *low = buffers[0], *next = buffers[1], *detail = buffers[2];
  halide_buffer_t *layers = buffers[3], *merged = buffers[4];

  int err = _process_forms(piece, backend, roi, low, 0, preview);
  if(err || !scales)
  {
    *image = low;
    return err;
  }

  for(int s = 1; s <= scales; ++s)
  {
    if(dt_dev_piece_shutdown(piece, TRUE)) return halide_error_code_generic_error;
    err = backend->retouch_wavelet(low, _wavelet_step(s, roi->scale / piece->iscale), next, detail);
    if(err) return err;

    const gboolean merging = merge > 0 && s >= merge;
    if(merging)
    {
      err = _accumulate(backend, &merged, &detail, &low, s == merge);
      if(err) return err;
    }

    halide_buffer_t *const layer = merging ? merged : detail;
    if(!preview || preview == s || merging)
    {
      err = _process_forms(piece, backend, roi, layer, s, preview);
      if(err) return err;
    }
    if(preview == s)
    {
      *image = layer;
      return _preview_levels(piece, backend, layer, low, next);
    }
    if(!preview && !merging)
    {
      err = _accumulate(backend, &layers, &detail, &low, s == 1);
      if(err) return err;
    }
    halide_buffer_t *const spare = low;
    low = next;
    next = spare;
  }

  err = _process_forms(piece, backend, roi, low, scales + 1, preview);
  if(err) return err;
  if(preview)
  {
    *image = low;
    return 0;
  }

  if(merged)
  {
    err = _accumulate(backend, &layers, &merged, &detail, merge == 1);
    if(err) return err;
  }
  *image = next;
  return backend->retouch_combine(layers, low, 1.f, next);
}

int process_halide(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  dt_iop_retouch_data_t *const d = piece->data;
  const dt_iop_retouch_params_t *const p = &d->params;
  const dt_halide_backend_t *const backend = call->backend;
  const halide_dimension_t *const in = call->input->dim;
  const dt_iop_roi_t roi = { in[0].min, in[1].min, in[0].extent, in[1].extent, piece->processed_roi_in.scale };
  const float zoom = roi.scale / piece->iscale;
  const int size = MIN(roi.width, roi.height) / zoom;
  int scales = p->num_scales;
  while(scales > 0 && ((1 << scales) > size || (1 << scales) * zoom >= size)) --scales;

  d->result = (dt_iop_retouch_result_t){ .scales = scales };
  for(int s = 1; s <= p->num_scales; ++s)
    if(_wavelet_step(s, zoom) > 0)
    {
      d->result.first_scale_visible = s;
      break;
    }

  const int requested = piece->plan.display & RT_DISPLAY_SCALE ? p->curr_scale : 0;
  const int preview = requested > p->num_scales ? scales + 1 : MIN(requested, scales);
  if(preview > 0 && preview <= scales && preview == p->curr_scale && (piece->plan.display & RT_AUTO_LEVELS))
    d->result.auto_scale = preview;
  const gboolean merge = p->merge_from_scale > 0 && p->merge_from_scale <= scales;
  const gboolean accumulate = scales > 0 && !preview && p->merge_from_scale != 1;
  const gboolean needed[] = { TRUE, scales > 0, scales > 0, accumulate, merge };
  dt_halide_buffer_t *scratch[5] = { NULL };
  halide_buffer_t *buffers[5] = { NULL };
  int err = halide_error_code_out_of_memory;
  for(int i = 0; i < 5; ++i)
    if(needed[i])
    {
      scratch[i] = dt_halide_alloc(backend, &roi);
      if(!scratch[i]) goto cleanup;
      buffers[i] = &scratch[i]->buffer;
    }

  err = backend->retouch_layer(call->input, call->input, _display_layer(piece), buffers[0]);
  if(err) goto cleanup;
  halide_buffer_t *image = NULL;
  err = _decompose(piece, backend, &roi, buffers, preview, &image);
  if(err) goto cleanup;

  if((piece->pipe->mask_display & DT_DEV_PIXELPIPE_DISPLAY_MASK) && !_display_layer(piece))
    err = backend->retouch_layer(image, call->input, FALSE, call->output);
  else
    err = backend->copy_window(image, 0, 0, call->output);

  if(!err && _display_layer(piece))
  {
    piece->pipe->mask_display = piece->plan.display & RT_DISPLAY_MASK
      ? DT_DEV_PIXELPIPE_DISPLAY_MASK : DT_DEV_PIXELPIPE_DISPLAY_PASSTHRU;
    piece->pipe->bypass_blendif = TRUE;
  }

cleanup:
  for(int i = 0; i < 5; ++i) dt_halide_free(scratch[i]);
  return err;
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
