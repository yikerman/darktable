/*
    This file is part of darktable,
    Copyright (C) 2010-2026 darktable developers.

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

#include "bauhaus/bauhaus.h"
#include "common/imagebuf.h"
#include "common/math.h"
#include "common/variables.h"
#include "common/utility.h"
#include "control/control.h"
#include "develop/develop.h"
#include "develop/imageop.h"
#include "develop/imageop_gui.h"
#include "dtgtk/button.h"
#include "dtgtk/resetlabel.h"
#include "dtgtk/togglebutton.h"
#include "gui/accelerators.h"
#include "gui/color_picker_proxy.h"
#include "gui/gtk.h"
#include "gui/gtkentry.h"
#include "iop/iop_api.h"

#include <gtk/gtk.h>
#include <inttypes.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <librsvg/rsvg.h>
// ugh, ugly hack. why do people break stuff all the time?
#ifndef RSVG_CAIRO_H
#include <librsvg/rsvg-cairo.h>
#endif

#include "common/file_location.h"
#include "common/metadata.h"

DT_MODULE_INTROSPECTION(7, dt_iop_watermark_params_t)

typedef enum dt_iop_watermark_base_scale_t
{
  DT_SCALE_MAINMENU_IMAGE            = 0,  // $DESCRIPTION: "image"
  DT_SCALE_MAINMENU_LARGER_BORDER    = 1,  // $DESCRIPTION: "larger border"
  DT_SCALE_MAINMENU_SMALLER_BORDER   = 2,  // $DESCRIPTION: "smaller border"
  DT_SCALE_MAINMENU_MARKERHEIGHT     = 3,  // $DESCRIPTION: "height"
  DT_SCALE_MAINMENU_ADVANCED         = 4   // $DESCRIPTION: "advanced options"
} dt_iop_watermark_base_scale_t;           // this is the first drop-down menu, always visible

typedef enum dt_iop_watermark_img_scale_t
{
  DT_SCALE_IMG_WIDTH                 = 1,  // $DESCRIPTION: "image width"
  DT_SCALE_IMG_HEIGHT                = 2,  // $DESCRIPTION: "image height"
  DT_SCALE_IMG_LARGER                = 3,  // $DESCRIPTION: "larger image border"
  DT_SCALE_IMG_SMALLER               = 4,  // $DESCRIPTION: "smaller image border"
} dt_iop_watermark_img_scale_t;            // advanced drop-down no. 1

typedef enum dt_iop_watermark_svg_scale_t
{
  DT_SCALE_SVG_WIDTH                 = 0,  // $DESCRIPTION: "marker width"
  DT_SCALE_SVG_HEIGHT                = 1,  // $DESCRIPTION: "marker height"
} dt_iop_watermark_svg_scale_t;            // advanced drop-down no. 1

typedef struct dt_iop_watermark_params_t
{
  /** opacity value of rendering watermark */
  float opacity; // $MIN: 0.0 $MAX: 100.0 $DEFAULT: 100.0
  /** scale value of rendering watermark */
  float scale;   // $MIN: 1.0 $MAX: 500.0 $DEFAULT: 100.0
  /** Pixel independent xoffset, 0 to 1 */
  float xoffset; // $MIN: -1.0 $MAX: 1.0, 0.001 $DEFAULT: 0.0 $DESCRIPTION: "x offset"
  /** Pixel independent yoffset, 0 to 1 */
  float yoffset; // $MIN: -1.0 $MAX: 1.0, 0.001 $DEFAULT: 0.0 $DESCRIPTION: "y offset"
  /** Alignment value 0-8 3x3 */
  int alignment; // $DEFAULT: 4
  /** Rotation **/
  float rotate;  // $MIN: -180.0 $MAX: 180.0 $DEFAULT: 0.0 $DESCRIPTION: "rotation"
  dt_iop_watermark_base_scale_t scale_base; // $DEFAULT: DT_SCALE_MAINMENU_IMAGE $DESCRIPTION: "scale on"
  dt_iop_watermark_img_scale_t scale_img; // $DEFAULT: DT_SCALE_IMG_LARGER $DESCRIPTION: "scale marker to"
  dt_iop_watermark_svg_scale_t scale_svg; // $DEFAULT: DT_SCALE_SVG_WIDTH $DESCRIPTION: "scale marker reference"
  char filename[DT_MAX_FILENAME_LEN];
  /* simple text */
  char text[512];
  /* text color */
  float color[3]; // $DEFAULT: 0.0
  /* text font */
  char font[64];
} dt_iop_watermark_params_t;

typedef struct dt_iop_watermark_data_t
{
  dt_iop_watermark_params_t params;
  gchar *document;
  gboolean svg;
} dt_iop_watermark_data_t;

typedef struct dt_iop_watermark_gui_data_t
{
  GtkWidget *watermarks;                             // watermark
  GList     *watermarks_filenames;                   // the actual filenames
  GtkWidget *refresh;                                // refresh watermarks...
  GtkWidget *align[9];                               // Alignment buttons
  GtkWidget *opacity, *scale, *x_offset, *y_offset;  // opacity, scale, xoffs, yoffs
  GtkWidget *scale_base;                             // "scale on"
  GtkWidget *scale_img;                              // scale reference of image
  GtkWidget *scale_svg;                              // scale reference of marker
  GtkWidget *rotate;
  GtkWidget *text;
  GtkWidget *colorpick;
  GtkWidget *fontsel;
  GtkWidget *color_picker_button;
} dt_iop_watermark_gui_data_t;

// option selection from module version 2 through 5
typedef enum dt_iop_watermark_base_scale_v2_t
{
  DT_SCALE_IMAGE = 0,         // $DESCRIPTION: "image"
  DT_SCALE_LARGER_BORDER = 1, // $DESCRIPTION: "larger border"
  DT_SCALE_SMALLER_BORDER = 2 // $DESCRIPTION: "smaller border"
} dt_iop_watermark_base_scale_v2_t;

int legacy_params(dt_iop_module_t *self,
                  const void *const old_params,
                  const int old_version,
                  void **new_params,
                  int32_t *new_params_size,
                  int *new_version)
{
  typedef struct dt_iop_watermark_params_v7_t
  {
    float opacity;
    float scale;
    float xoffset;
    float yoffset;
    int alignment;
    float rotate;
    dt_iop_watermark_base_scale_t scale_base;
    dt_iop_watermark_img_scale_t scale_img;
    dt_iop_watermark_svg_scale_t scale_svg;
    char filename[DT_MAX_FILENAME_LEN];
    char text[512];
    float color[3];
    char font[64];
  } dt_iop_watermark_params_v7_t;

  typedef struct dt_iop_watermark_params_v6_t
  {
    /** opacity value of rendering watermark */
    float opacity;
    /** scale value of rendering watermark */
    float scale;
    /** Pixel independent xoffset, 0 to 1 */
    float xoffset;
    /** Pixel independent yoffset, 0 to 1 */
    float yoffset;
    /** Alignment value 0-8 3x3 */
    int alignment;
    /** Rotation **/
    float rotate;
    dt_iop_watermark_base_scale_t scale_base;
    dt_iop_watermark_img_scale_t scale_img;
    dt_iop_watermark_svg_scale_t scale_svg;
    char filename[64];
    /* simple text */
    char text[512];
    /* text color */
    float color[3];
    /* text font */
    char font[64];
  } dt_iop_watermark_params_v6_t;

  if(old_version == 1)
  {
    typedef struct dt_iop_watermark_params_v1_t
    {
      /** opacity value of rendering watermark */
      float opacity;
      /** scale value of rendering watermark */
      float scale;
      /** Pixel independent xoffset, 0 to 1 */
      float xoffset;
      /** Pixel independent yoffset, 0 to 1 */
      float yoffset;
      /** Alignment value 0-8 3x3 */
      int alignment;
      char filename[64];
    } dt_iop_watermark_params_v1_t;

    const dt_iop_watermark_params_v1_t *o = (dt_iop_watermark_params_v1_t *)old_params;
    dt_iop_watermark_params_v6_t *n = malloc(sizeof(dt_iop_watermark_params_v6_t));

    n->opacity = o->opacity;
    n->scale = o->scale;
    n->xoffset = o->xoffset;
    n->yoffset = o->yoffset;
    n->alignment = o->alignment;
    n->rotate = 0.0;
    n->scale_base = DT_SCALE_MAINMENU_IMAGE;
    n->scale_img = DT_SCALE_IMG_LARGER;
    n->scale_svg = DT_SCALE_SVG_WIDTH;
    dt_strlcpy_fixed_to_fixed(n->filename, sizeof(n->filename), o->filename, sizeof(o->filename));
    dt_strlcpy_to_fixed(n->text, "", sizeof(n->text));
    dt_strlcpy_to_fixed(n->font, "DejaVu Sans 10", sizeof(n->font));
    n->color[0] = n->color[1] = n->color[2] = 0;

    *new_params = n;
    *new_params_size = sizeof(dt_iop_watermark_params_v6_t);
    *new_version = 6;
    return 0;
  }
  else if(old_version == 2)
  {
    typedef struct dt_iop_watermark_params_v2_t
    {
      /** opacity value of rendering watermark */
      float opacity;
      /** scale value of rendering watermark */
      float scale;
      /** Pixel independent xoffset, 0 to 1 */
      float xoffset;
      /** Pixel independent yoffset, 0 to 1 */
      float yoffset;
      /** Alignment value 0-8 3x3 */
      int alignment;
      dt_iop_watermark_base_scale_v2_t sizeto;
      char filename[64];
    } dt_iop_watermark_params_v2_t;

    const dt_iop_watermark_params_v2_t *o = (dt_iop_watermark_params_v2_t *)old_params;
    dt_iop_watermark_params_v6_t *n = malloc(sizeof(dt_iop_watermark_params_v6_t));

    n->opacity = o->opacity;
    n->scale = o->scale;
    n->xoffset = o->xoffset;
    n->yoffset = o->yoffset;
    n->alignment = o->alignment;
    n->rotate = 0.0;
    n->scale_base = (dt_iop_watermark_base_scale_t)o->sizeto;
    n->scale_img = DT_SCALE_IMG_LARGER;
    n->scale_svg = DT_SCALE_SVG_WIDTH;
    dt_strlcpy_fixed_to_fixed(n->filename, sizeof(n->filename), o->filename, sizeof(o->filename));
    dt_strlcpy_to_fixed(n->text, "", sizeof(n->text));
    dt_strlcpy_to_fixed(n->font, "DejaVu Sans 10", sizeof(n->font));
    n->color[0] = n->color[1] = n->color[2] = 0;

    *new_params = n;
    *new_params_size = sizeof(dt_iop_watermark_params_v6_t);
    *new_version = 6;
    return 0;
  }
  else if(old_version == 3)
  {
    typedef struct dt_iop_watermark_params_v3_t
    {
      /** opacity value of rendering watermark */
      float opacity;
      /** scale value of rendering watermark */
      float scale;
      /** Pixel independent xoffset, 0 to 1 */
      float xoffset;
      /** Pixel independent yoffset, 0 to 1 */
      float yoffset;
      /** Alignment value 0-8 3x3 */
      int alignment;
      /** Rotation **/
      float rotate;
      dt_iop_watermark_base_scale_v2_t sizeto;
      char filename[64];
    } dt_iop_watermark_params_v3_t;

    const dt_iop_watermark_params_v3_t *o = (dt_iop_watermark_params_v3_t *)old_params;
    dt_iop_watermark_params_v6_t *n = malloc(sizeof(dt_iop_watermark_params_v6_t));

    n->opacity = o->opacity;
    n->scale = o->scale;
    n->xoffset = o->xoffset;
    n->yoffset = o->yoffset;
    n->alignment = o->alignment;
    n->rotate = o->rotate;
    n->scale_base = (dt_iop_watermark_base_scale_t)o->sizeto;
    n->scale_img = DT_SCALE_IMG_LARGER;
    n->scale_svg = DT_SCALE_SVG_WIDTH;
    dt_strlcpy_fixed_to_fixed(n->filename, sizeof(n->filename), o->filename, sizeof(o->filename));
    dt_strlcpy_to_fixed(n->text, "", sizeof(n->text));
    dt_strlcpy_to_fixed(n->font, "DejaVu Sans 10", sizeof(n->font));
    n->color[0] = n->color[1] = n->color[2] = 0;

    *new_params = n;
    *new_params_size = sizeof(dt_iop_watermark_params_v6_t);
    *new_version = 6;
    return 0;
  }
  else if(old_version == 4)
  {
    typedef struct dt_iop_watermark_params_v4_t
    {
      /** opacity value of rendering watermark */
      float opacity;
      /** scale value of rendering watermark */
      float scale;
      /** Pixel independent xoffset, 0 to 1 */
      float xoffset;
      /** Pixel independent yoffset, 0 to 1 */
      float yoffset;
      /** Alignment value 0-8 3x3 */
      int alignment;
      /** Rotation **/
      float rotate;
      dt_iop_watermark_base_scale_v2_t sizeto;
      char filename[64];
      /* simple text */
      char text[64];
      /* text color */
      float color[3];
      /* text font */
      char font[64];
    } dt_iop_watermark_params_v4_t;

    const dt_iop_watermark_params_v4_t *o = (dt_iop_watermark_params_v4_t *)old_params;
    dt_iop_watermark_params_v6_t *n = malloc(sizeof(dt_iop_watermark_params_v6_t));

    n->opacity = o->opacity;
    n->scale = o->scale;
    n->xoffset = o->xoffset;
    n->yoffset = o->yoffset;
    n->alignment = o->alignment;
    n->rotate = o->rotate;
    n->scale_base = (dt_iop_watermark_base_scale_t)o->sizeto;
    n->scale_img = DT_SCALE_IMG_LARGER;
    n->scale_svg = DT_SCALE_SVG_WIDTH;
    dt_strlcpy_fixed_to_fixed(n->filename, sizeof(n->filename), o->filename, sizeof(o->filename));
    dt_strlcpy_fixed_to_fixed(n->text, sizeof(n->text), o->text, sizeof(o->text));
    dt_strlcpy_fixed_to_fixed(n->font, sizeof(n->font), o->font, sizeof(o->font));
    n->color[0] = o->color[0];
    n->color[1] = o->color[1];
    n->color[2] = o->color[2];

    *new_params = n;
    *new_params_size = sizeof(dt_iop_watermark_params_v6_t);
    *new_version = 6;
    return 0;
  }
  else if(old_version == 5)
  {
    typedef struct dt_iop_watermark_params_v5_t
    {
      /** opacity value of rendering watermark */
      float opacity;
      /** scale value of rendering watermark */
      float scale;
      /** Pixel independent xoffset, 0 to 1 */
      float xoffset;
      /** Pixel independent yoffset, 0 to 1 */
      float yoffset;
      /** Alignment value 0-8 3x3 */
      int alignment;
      /** Rotation **/
      float rotate;
      dt_iop_watermark_base_scale_v2_t sizeto;
      char filename[64];
      /* simple text */
      char text[512];
      /* text color */
      float color[3];
      /* text font */
      char font[64];
    } dt_iop_watermark_params_v5_t;

    const dt_iop_watermark_params_v5_t *o = (dt_iop_watermark_params_v5_t *)old_params;
    dt_iop_watermark_params_v6_t *n = malloc(sizeof(dt_iop_watermark_params_v6_t));

    n->opacity = o->opacity;
    n->scale = o->scale;
    n->xoffset = o->xoffset;
    n->yoffset = o->yoffset;
    n->alignment = o->alignment;
    n->rotate = o->rotate;
    n->scale_base = (dt_iop_watermark_base_scale_t)o->sizeto;
    n->scale_img = DT_SCALE_IMG_LARGER;
    n->scale_svg = DT_SCALE_SVG_WIDTH;
    dt_strlcpy_fixed_to_fixed(n->filename, sizeof(n->filename), o->filename, sizeof(o->filename));
    dt_strlcpy_fixed_to_fixed(n->text, sizeof(n->text), o->text, sizeof(o->text));
    dt_strlcpy_fixed_to_fixed(n->font, sizeof(n->font), o->font, sizeof(o->font));
    n->color[0] = o->color[0];
    n->color[1] = o->color[1];
    n->color[2] = o->color[2];

    *new_params = n;
    *new_params_size = sizeof(dt_iop_watermark_params_v6_t);
    *new_version = 6;
    return 0;
  }
  else if(old_version == 6)
  {
    const dt_iop_watermark_params_v6_t *o = (dt_iop_watermark_params_v6_t *)old_params;
    dt_iop_watermark_params_v7_t *n = malloc(sizeof(dt_iop_watermark_params_v7_t));

    n->opacity = o->opacity;
    n->scale = o->scale;
    n->xoffset = o->xoffset;
    n->yoffset = o->yoffset;
    n->alignment = o->alignment;
    n->rotate = o->rotate;
    n->scale_base = o->scale_base;
    n->scale_img = o->scale_img;
    n->scale_svg = o->scale_svg;
    dt_strlcpy_fixed_to_fixed(n->filename, sizeof(n->filename), o->filename, sizeof(o->filename));
    dt_strlcpy_fixed_to_fixed(n->text, sizeof(n->text), o->text, sizeof(o->text));
    dt_strlcpy_fixed_to_fixed(n->font, sizeof(n->font), o->font, sizeof(o->font));
    n->color[0] = o->color[0];
    n->color[1] = o->color[1];
    n->color[2] = o->color[2];

    *new_params = n;
    *new_params_size = sizeof(dt_iop_watermark_params_v7_t);
    *new_version = 7;
    return 0;
  }

  return 1;
}


const char *name()
{
  return _("watermark");
}

const char **description(dt_iop_module_t *self)
{
  return dt_iop_set_description
    (self,
     _("overlay an SVG watermark like a signature on the image"),
     _("creative"),
     _("non-linear, RGB, display-referred"),
     _("non-linear, RGB"),
     _("non-linear, RGB, display-referred"));
}

int flags()
{
  return IOP_FLAGS_INCLUDE_IN_STYLES | IOP_FLAGS_SUPPORTS_BLENDING;
}

int default_group()
{
  return IOP_GROUP_EFFECT | IOP_GROUP_EFFECTS;
}

int operation_tags()
{
  return IOP_TAG_DECORATION;
}

dt_iop_colorspace_type_t default_colorspace(dt_iop_module_t *self,
                                            dt_dev_pixelpipe_t *pipe,
                                            dt_dev_pixelpipe_iop_t *piece)
{
  return IOP_CS_RGB;
}

// sets text / color / font widgets sensitive based on watermark file type
static void _text_color_font_set_sensitive(const dt_iop_watermark_gui_data_t *g,
                                           const gchar *filename)
{
  const gchar *extension = strrchr(filename, '.');
  if(extension)
  {
    const gboolean active = !g_ascii_strcasecmp(extension, ".svg");
    gtk_widget_set_sensitive(GTK_WIDGET(g->colorpick), active);
    gtk_widget_set_sensitive(GTK_WIDGET(g->color_picker_button), active);
    gtk_widget_set_sensitive(GTK_WIDGET(g->text), active);
    gtk_widget_set_sensitive(GTK_WIDGET(g->fontsel), active);
  }
}

static void _combo_box_set_active_text(const dt_iop_watermark_gui_data_t *g,
                                       const gchar *text)
{
  int i = 0;
  for(const GList *iter = g->watermarks_filenames; iter; iter = g_list_next(iter))
  {
    if(!g_strcmp0((gchar *)iter->data, text))
    {
      dt_bauhaus_combobox_set(g->watermarks, i);
      _text_color_font_set_sensitive(g, text);
      return;
    }
    i++;
  }
}

// replace < and > with &lt; and &gt;. any more? Yes! & -> &amp;
static gchar *_string_escape(const gchar *string)
{
  gchar *result, *result_old;
  result = dt_util_str_replace(string, "&", "&amp;");

  result_old = result;
  result = dt_util_str_replace(result_old, "<", "&lt;");
  g_free(result_old);

  result_old = result;
  result = dt_util_str_replace(result_old, ">", "&gt;");
  g_free(result_old);

  return result;
}

static gchar *_string_substitute(gchar *string,
                                 const gchar *search,
                                 const gchar *replace)
{
  gchar *_replace = _string_escape(replace);
  gchar *result = dt_util_str_replace(string, search, _replace);
  g_free(_replace);
  g_free(string);  // dt_util_str_replace always returns a new string,
                   // and we don't need the original after this func
  return result;
}

static gchar *_expand_svg(const dt_iop_watermark_params_t *p,
                          const dt_imgid_t imgid,
                          gchar *doc)
{
  if(p->text[0]) doc = _string_substitute(doc, "$(WATERMARK_TEXT)", p->text);
  if(strstr(doc, "$(WATERMARK_FONT_"))
  {
    PangoFontDescription *font = pango_font_description_from_string(p->font);
    const char *family = pango_font_description_get_family(font);
    const PangoStyle style = pango_font_description_get_style(font);
    gchar weight[16];
    g_snprintf(weight, sizeof(weight), "%d", pango_font_description_get_weight(font));
    doc = _string_substitute(doc, "$(WATERMARK_FONT_FAMILY)", family ? family : "");
    doc = _string_substitute(doc, "$(WATERMARK_FONT_STYLE)",
                             style == PANGO_STYLE_OBLIQUE ? "oblique" :
                             style == PANGO_STYLE_ITALIC ? "italic" : "normal");
    doc = _string_substitute(doc, "$(WATERMARK_FONT_WEIGHT)", weight);
    pango_font_description_free(font);
  }
  if(strstr(doc, "$(WATERMARK_COLOR)"))
  {
    const GdkRGBA c = { p->color[0], p->color[1], p->color[2], 1.f };
    gchar *color = gdk_rgba_to_string(&c);
    doc = _string_substitute(doc, "$(WATERMARK_COLOR)", color);
    g_free(color);
  }

  // variable expansion also interprets backslash escapes in literal text
  if(!strstr(doc, "$(") && !strchr(doc, '\\')) return doc;

  dt_variables_params_t *params;
  dt_variables_params_init(&params);
  char image_path[PATH_MAX] = { 0 };
  dt_image_full_path(imgid, image_path, sizeof(image_path), NULL);
  params->filename = image_path;
  params->jobcode = "infos";
  params->use_html_newline = TRUE;
  params->sequence = 0;
  params->imgid = imgid;
  dt_variables_set_tags_flags(params, dt_lib_export_metadata_get_conf_flags());
  gchar *expanded = dt_variables_expand(params, doc, FALSE);
  dt_variables_params_destroy(params);
  g_free(doc);
  return expanded;
}

static void _resolve_watermark(dt_dev_pixelpipe_iop_t *piece, const dt_iop_buffer_dsc_t *input)
{
  dt_iop_watermark_data_t *const d = piece->data;
  const char *const filename = d->params.filename;
  g_clear_pointer(&d->document, g_free);
  gsize length = 0;
  if(d->svg || dt_util_strcase_ends_with_extension(filename, "png"))
  {
    gchar *path = g_build_filename(darktable.configdir, "watermarks", filename, NULL);
    if(!g_file_test(path, G_FILE_TEST_EXISTS))
    {
      g_free(path);
      path = g_build_filename(darktable.datadir, "watermarks", filename, NULL);
    }
    if(g_file_get_contents(path, &d->document, &length, NULL) && d->svg)
    {
      d->document = _expand_svg(&d->params, piece->pipe->image.id, d->document);
      length = strlen(d->document);
    }
    g_free(path);
  }

  // both the operation and blend caches must identify the bytes we render
  piece->resolved = d->document;
  piece->resolved_size = length;
}

typedef struct dt_watermark_layout_t
{
  float scale, width, height;
  float x, y;
} dt_watermark_layout_t;

static dt_watermark_layout_t _layout(const dt_iop_watermark_params_t *p,
                                      const float iw, const float ih,
                                      const float mw, const float mh,
                                      const float roi_scale, const float angle)
{
  // choose the reference edges once for both rasterization and placement
  gboolean by_width = mw > mh;
  float base = by_width ? iw : ih;
  float wbase = iw, hbase = ih;
  switch(p->scale_base)
  {
    case DT_SCALE_MAINMENU_LARGER_BORDER:
      base = wbase = hbase = MAX(iw, ih);
      break;
    case DT_SCALE_MAINMENU_SMALLER_BORDER:
      base = wbase = hbase = MIN(iw, ih);
      break;
    case DT_SCALE_MAINMENU_MARKERHEIGHT:
      base = ih;
      by_width = FALSE;
      break;
    case DT_SCALE_MAINMENU_ADVANCED:
      by_width = p->scale_svg == DT_SCALE_SVG_WIDTH;
      switch(p->scale_img)
      {
        case DT_SCALE_IMG_WIDTH: base = iw; break;
        case DT_SCALE_IMG_HEIGHT: base = ih; break;
        case DT_SCALE_IMG_LARGER: base = MAX(iw, ih); break;
        default: base = MIN(iw, ih); break;
      }
      break;
    default:
      break;
  }

  const float fraction = p->scale / 100.f;
  const float edge = base * fraction;
  const float width = by_width ? edge : mw * (edge / mh);
  const float height = by_width ? mh * (edge / mw) : edge;
  const float dx = (fabsf(width * cosf(angle)) + fabsf(height * sinf(angle)) - width) / 2.f;
  const float dy = (fabsf(width * sinf(angle)) + fabsf(height * cosf(angle)) - height) / 2.f;
  const float x[] = { dx, (iw - width) / 2.f, iw - width - dx };
  const float y[] = { dy, (ih - height) / 2.f, ih - height - dy };
  const gboolean aligned = p->alignment >= 0 && p->alignment < 9;
  return (dt_watermark_layout_t){
    .scale = base / (by_width ? mw : mh) * roi_scale * fraction,
    .width = width, .height = height,
    .x = (aligned ? x[p->alignment % 3] : 0.f) + p->xoffset * wbase,
    .y = (aligned ? y[p->alignment / 3] : 0.f) + p->yoffset * hbase
  };
}

static cairo_status_t _read_png(void *stream, unsigned char *data, unsigned int length)
{
  gsize count;
  return g_input_stream_read_all(stream, data, length, &count, NULL, NULL) && count == length
    ? CAIRO_STATUS_SUCCESS : CAIRO_STATUS_READ_ERROR;
}

static cairo_surface_t *_render_watermark(const dt_dev_pixelpipe_iop_t *piece,
                                          const dt_iop_roi_t *roi_in,
                                          const dt_iop_roi_t *roi_out)
{
  const dt_iop_watermark_data_t *const d = piece->data;
  RsvgHandle *svg = NULL;
  cairo_surface_t *marker = NULL;
  int width, height;
  if(d->svg)
  {
    GError *error = NULL;
    svg = rsvg_handle_new_from_data(piece->resolved, piece->resolved_size, &error);
    if(!svg)
    {
      dt_print(DT_DEBUG_ALWAYS, "[watermark] error processing svg file: %s", error->message);
      g_error_free(error);
      return NULL;
    }
    const RsvgDimensionData size = dt_get_svg_dimension(svg);
    width = MAX(size.width, 1);
    height = MAX(size.height, 1);
  }
  else
  {
    GInputStream *stream = g_memory_input_stream_new_from_data(piece->resolved, piece->resolved_size, NULL);
    marker = cairo_image_surface_create_from_png_stream(_read_png, stream);
    g_object_unref(stream);
    if(cairo_surface_status(marker) != CAIRO_STATUS_SUCCESS)
    {
      dt_print(DT_DEBUG_ALWAYS, "[watermark] error processing png file: %s",
               cairo_status_to_string(cairo_surface_status(marker)));
      cairo_surface_destroy(marker);
      return NULL;
    }
    width = cairo_image_surface_get_width(marker);
    height = cairo_image_surface_get_height(marker);
  }

  const float angle = deg2radf(-d->params.rotate);
  const dt_watermark_layout_t layout =
    _layout(&d->params, piece->buf_in.width, piece->buf_in.height, width, height, roi_out->scale, angle);
  const float margin = d->svg ? ceilf(3.f * layout.scale) : 0.f;
  if(svg)
  {
    // rasterize before rotation to avoid distorted text in librsvg. Keep
    // the historical margins for glyphs outside the document bounds
    marker = cairo_image_surface_create(CAIRO_FORMAT_ARGB32,
                                        (int)(width * layout.scale + 3 * margin),
                                        (int)(height * layout.scale + 3 * margin));
    cairo_t *cr = cairo_create(marker);
    cairo_translate(cr, margin, margin);
    cairo_scale(cr, layout.scale, layout.scale);
    dt_render_svg(svg, cr, width, height, 0, 0);
    cairo_destroy(cr);
    g_object_unref(svg);
  }

  cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, roi_out->width, roi_out->height);
  cairo_t *cr = cairo_create(surface);
  const float cx = layout.width / 2.f * roi_out->scale;
  const float cy = layout.height / 2.f * roi_out->scale;
  cairo_translate(cr, -roi_in->x, -roi_in->y);
  cairo_translate(cr, layout.x * roi_out->scale, layout.y * roi_out->scale);
  cairo_translate(cr, cx, cy);
  cairo_rotate(cr, angle);
  cairo_translate(cr, -cx, -cy);
  if(!d->svg) cairo_scale(cr, layout.scale, layout.scale);
  cairo_set_source_surface(cr, marker, -margin, -margin);
  cairo_paint(cr);
  const cairo_status_t status = cairo_status(cr);
  cairo_destroy(cr);
  cairo_surface_destroy(marker);
  if(status != CAIRO_STATUS_SUCCESS)
  {
    dt_print(DT_DEBUG_ALWAYS, "[watermark] cairo error: %s", cairo_status_to_string(status));
    cairo_surface_destroy(surface);
    return NULL;
  }
  cairo_surface_flush(surface);
  return surface;
}

void process(dt_iop_module_t *self,
             dt_dev_pixelpipe_iop_t *piece,
             const void *const ivoid,
             void *const ovoid,
             const dt_iop_roi_t *const roi_in,
             const dt_iop_roi_t *const roi_out)
{
  const dt_iop_watermark_data_t *const d = piece->data;
  cairo_surface_t *surface = NULL;
  if(piece->resolved_size)
  {
    // font rendering in librsvg and cairo requires serialization
    dt_pthread_mutex_lock(&darktable.plugin_threadsafe);
    surface = _render_watermark(piece, roi_in, roi_out);
    dt_pthread_mutex_unlock(&darktable.plugin_threadsafe);
  }
  if(!surface)
  {
    dt_iop_image_copy_by_size(ovoid, ivoid, roi_out->width, roi_out->height, piece->colors);
    return;
  }

  const float *const restrict in = ivoid;
  float *const restrict out = ovoid;
  const guint8 *const pixels = cairo_image_surface_get_data(surface);
  const float opacity = d->params.opacity / 100.f;
  const size_t count = (size_t)roi_out->width * roi_out->height;
  DT_OMP_FOR()
  for(size_t j = 0; j < count; j++)
  {
    const float *const i = in + 4*j;
    float *const o = out + 4*j;
    const guint8 *const s = pixels + 4*j;
    const float alpha = (s[3] / 255.f) * opacity;
    // cairo supplies premultiplied color
    o[0] = (1.f - alpha) * i[0] + opacity * (s[2] / 255.f);
    o[1] = (1.f - alpha) * i[1] + opacity * (s[1] / 255.f);
    o[2] = (1.f - alpha) * i[2] + opacity * (s[0] / 255.f);
    o[3] = i[3];
  }
  cairo_surface_destroy(surface);
}

static void _watermark_callback(GtkWidget *tb,
                                dt_iop_module_t *self)
{
  const dt_iop_watermark_gui_data_t *g = self->gui_data;

  DT_GUARD_GUI_UPDATE();
  dt_iop_watermark_params_t *p = self->params;
  const int n = dt_bauhaus_combobox_get(g->watermarks);
  dt_strlcpy_to_fixed(p->filename,
                      (char *)g_list_nth_data(g->watermarks_filenames, n),
                      sizeof(p->filename));
  _text_color_font_set_sensitive(g, p->filename);
  dt_dev_add_history_item(darktable.develop, self, TRUE);
}

void color_picker_apply(dt_iop_module_t *self,
                        GtkWidget *picker,
                        dt_dev_pixelpipe_t *pipe)
{
  const dt_iop_watermark_gui_data_t *g = self->gui_data;
  dt_iop_watermark_params_t *p = self->params;

  if(fabsf(p->color[0] - self->picked_color[0]) < 0.0001f
     && fabsf(p->color[1] - self->picked_color[1]) < 0.0001f
     && fabsf(p->color[2] - self->picked_color[2]) < 0.0001f)
  {
    // interrupt infinite loops
    return;
  }

  const GdkRGBA c = {.red   = self->picked_color[0],
                     .green = self->picked_color[1],
                     .blue  = self->picked_color[2],
                     .alpha = 1.0 };

  p->color[0] = self->picked_color[0];
  p->color[1] = self->picked_color[1];
  p->color[2] = self->picked_color[2];
  gtk_color_chooser_set_rgba(GTK_COLOR_CHOOSER(g->colorpick), &c);

  dt_dev_add_history_item(darktable.develop, self, TRUE);
}

static void _load_watermarks(const char *basedir,
                             dt_iop_watermark_gui_data_t *g)
{
  GList *files = NULL;
  char *watermarks_dir = g_build_filename(basedir, "watermarks", NULL);
  GDir *dir = g_dir_open(watermarks_dir, 0, NULL);
  if(dir)
  {
    const gchar *d_name;
    while((d_name = g_dir_read_name(dir)))
      files = g_list_prepend(files, g_strdup(d_name));
    g_dir_close(dir);
  }

  files = g_list_sort(files, (GCompareFunc)g_strcmp0);
  for(GList *iter = files; iter; iter = g_list_next(iter))
  {
    char *filename = iter->data;
    gchar *extension = strrchr(filename, '.');
    if(extension)
    {
      // we add only supported file formats to the list
      if(!g_ascii_strcasecmp(extension, ".svg")
         || !g_ascii_strcasecmp(extension, ".png"))
      {
        // remember the whole filename for later
        g->watermarks_filenames = g_list_append(g->watermarks_filenames,
                                                g_strdup(filename));
        // ... and build string shown in the gui
        *extension = '\0';
        extension++;
        gchar *text = g_strdup_printf("%s (%s)", filename, extension);
        dt_bauhaus_combobox_add(g->watermarks, text);
        g_free(text);
      }
    }
  }

  g_list_free_full(files, g_free);
  g_free(watermarks_dir);
}

static void _refresh_watermarks(dt_iop_module_t *self)
{
  dt_iop_watermark_gui_data_t *g = self->gui_data;
  const dt_iop_watermark_params_t *p = self->params;

  g_signal_handlers_block_by_func(g->watermarks, _watermark_callback, self);

  // Clear combobox...
  dt_bauhaus_combobox_clear(g->watermarks);
  g_list_free_full(g->watermarks_filenames, g_free);
  g->watermarks_filenames = NULL;

  // check watermarkdir and update combo with entries...
  gchar configdir[PATH_MAX] = { 0 };
  gchar datadir[PATH_MAX] = { 0 };
  dt_loc_get_datadir(datadir, sizeof(datadir));
  dt_loc_get_user_config_dir(configdir, sizeof(configdir));

  _load_watermarks(datadir, g);
  _load_watermarks(configdir, g);

  _combo_box_set_active_text(g, p->filename);

  g_signal_handlers_unblock_by_func(g->watermarks, _watermark_callback, self);
}

static void _refresh_callback(GtkWidget *tb,
                              dt_iop_module_t *self)
{
  _refresh_watermarks(self);
  if(self->enabled) dt_dev_reprocess_all(self->dev);
}

static void _alignment_callback(const GtkWidget *tb,
                                dt_iop_module_t *self)
{
  int index = -1;
  const dt_iop_watermark_gui_data_t *g = self->gui_data;

  DT_GUARD_GUI_UPDATE();
  dt_iop_watermark_params_t *p = self->params;


  for(int i = 0; i < 9; i++)
  {
    /* block signal handler */
    g_signal_handlers_block_by_func(g->align[i], _alignment_callback, self);

    if(GTK_WIDGET(g->align[i]) == tb)
    {
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->align[i]), TRUE);
      index = i;
    }
    else
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->align[i]), FALSE);

    /* unblock signal handler */
    g_signal_handlers_unblock_by_func(g->align[i], _alignment_callback, self);
  }
  p->alignment = index;
  dt_dev_add_history_item(darktable.develop, self, TRUE);
}

static void _text_callback(GtkWidget *entry,
                           dt_iop_module_t *self)
{
  DT_GUARD_GUI_UPDATE();
  dt_iop_watermark_params_t *p = self->params;
  dt_strlcpy_to_fixed(p->text, gtk_entry_get_text(GTK_ENTRY(entry)), sizeof(p->text));
  dt_conf_set_string("plugins/darkroom/watermark/text", p->text);
  dt_dev_add_history_item(darktable.develop, self, TRUE);
}

static void _colorpick_color_set(GtkColorButton *widget,
                                 dt_iop_module_t *self)
{
  DT_GUARD_GUI_UPDATE();
  dt_iop_watermark_params_t *p = self->params;

  GdkRGBA c;
  gtk_color_chooser_get_rgba(GTK_COLOR_CHOOSER(widget), &c);
  p->color[0] = c.red;
  p->color[1] = c.green;
  p->color[2] = c.blue;

  dt_conf_set_float("plugins/darkroom/watermark/color_red", p->color[0]);
  dt_conf_set_float("plugins/darkroom/watermark/color_green", p->color[1]);
  dt_conf_set_float("plugins/darkroom/watermark/color_blue", p->color[2]);
  dt_dev_add_history_item(darktable.develop, self, TRUE);
}

static void _fontsel_callback(GtkWidget *button,
                              dt_iop_module_t *self)
{
  DT_GUARD_GUI_UPDATE();
  dt_iop_watermark_params_t *p = self->params;

  gchar *fontname = gtk_font_chooser_get_font(GTK_FONT_CHOOSER(button));
  dt_strlcpy_to_fixed(p->font, fontname, sizeof(p->font));
  g_free(fontname);
  dt_conf_set_string("plugins/darkroom/watermark/font", p->font);
  dt_dev_add_history_item(darktable.develop, self, TRUE);
}

static void _terminate_strings(dt_iop_watermark_params_t *p)
{
  // the fixed-size fields in a history blob need not have a terminator
  p->filename[sizeof(p->filename) - 1] = '\0';
  p->text[sizeof(p->text) - 1] = '\0';
  p->font[sizeof(p->font) - 1] = '\0';
}

void commit_params(dt_iop_module_t *self,
                   dt_iop_params_t *p1,
                   dt_dev_pixelpipe_t *pipe,
                   dt_dev_pixelpipe_iop_t *piece)
{
  dt_iop_watermark_data_t *const d = piece->data;
  d->params = *(const dt_iop_watermark_params_t *)p1;
  _terminate_strings(&d->params);
  d->svg = dt_util_strcase_ends_with_extension(d->params.filename, "svg");
}

void init_pipe(dt_iop_module_t *self,
               dt_dev_pixelpipe_t *pipe,
               dt_dev_pixelpipe_iop_t *piece)
{
  piece->data = calloc(1, sizeof(dt_iop_watermark_data_t));
  piece->resolve = _resolve_watermark;
}

void cleanup_pipe(dt_iop_module_t *self,
                  dt_dev_pixelpipe_t *pipe,
                  dt_dev_pixelpipe_iop_t *piece)
{
  dt_iop_watermark_data_t *const d = piece->data;
  g_free(d->document);
  free(d);
  piece->data = NULL;
}

void gui_update(dt_iop_module_t *self)
{
  const dt_iop_watermark_gui_data_t *g = self->gui_data;
  dt_iop_watermark_params_t *p = self->params;
  _terminate_strings(p);
  for(int i = 0; i < 9; i++)
  {
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->align[i]), FALSE);
  }
  if(p->alignment >= 0 && p->alignment < 9)
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->align[p->alignment]), TRUE);
  _combo_box_set_active_text(g, p->filename);
  gtk_entry_set_text(GTK_ENTRY(g->text), p->text);
  const GdkRGBA color = (GdkRGBA){.red   = p->color[0],
                                  .green = p->color[1],
                                  .blue  = p->color[2],
                                  .alpha = 1.0 };
  gtk_color_chooser_set_rgba(GTK_COLOR_CHOOSER(g->colorpick), &color);
  gtk_font_chooser_set_font(GTK_FONT_CHOOSER(g->fontsel), p->font);

  if(p->scale_base == DT_SCALE_MAINMENU_ADVANCED)
  {
    gtk_widget_set_visible(GTK_WIDGET(g->scale_img), TRUE);
    gtk_widget_set_visible(GTK_WIDGET(g->scale_svg), TRUE);
  }
  else
  {
    gtk_widget_set_visible(GTK_WIDGET(g->scale_img), FALSE);
    gtk_widget_set_visible(GTK_WIDGET(g->scale_svg), FALSE);
  }
}

void gui_changed(dt_iop_module_t *self,
                 GtkWidget *w,
                 void *previous)
{
  const dt_iop_watermark_gui_data_t *g = self->gui_data;
  const dt_iop_watermark_params_t *p = self->params;

  if(w == g->scale_base)
  {
    if(p->scale_base == DT_SCALE_MAINMENU_ADVANCED)
    {
      gtk_widget_set_visible(GTK_WIDGET(g->scale_img), TRUE);
      gtk_widget_set_visible(GTK_WIDGET(g->scale_svg), TRUE);
    }
    else
    {
      gtk_widget_set_visible(GTK_WIDGET(g->scale_img), FALSE);
      gtk_widget_set_visible(GTK_WIDGET(g->scale_svg), FALSE);
    }
  }
}

void init(dt_iop_module_t *self)
{
  dt_iop_default_init(self);

  dt_iop_watermark_params_t *d = self->default_params;

  dt_strlcpy_to_fixed(d->filename, "darktable.svg", sizeof(d->filename));
  dt_strlcpy_to_fixed(d->font, "DejaVu Sans 10", sizeof(d->font));
}

static void _request_render(dt_iop_module_t *self)
{
  // the plan compares expanded content. Thumbnails have a separate cache
  dt_dev_reprocess_all(self->dev);
  dt_history_hash_unset_mipmap(self->dev->image_storage.id);
}

static void _metadata_changed(gpointer instance,
                              const int type,
                              dt_iop_module_t *self)
{
  if(self && self->enabled) _request_render(self);
}

static void _tag_changed(gpointer instance,
                         dt_iop_module_t *self)
{
  if(self && self->enabled) _request_render(self);
}

void gui_init(dt_iop_module_t *self)
{
  dt_iop_watermark_gui_data_t *g = IOP_GUI_ALLOC(watermark);
  dt_iop_watermark_params_t *p = self->params;

  GtkGrid *grid = GTK_GRID(gtk_grid_new());
  gtk_grid_set_row_spacing(grid, DT_BAUHAUS_SPACE);
  gtk_grid_set_column_spacing(grid, DT_PIXEL_APPLY_DPI(10));
  int line = 0;

  // Add the marker combobox
  gchar configdir[PATH_MAX] = { 0 };
  gchar datadir[PATH_MAX] = { 0 };
  dt_loc_get_datadir(datadir, sizeof(datadir));
  dt_loc_get_user_config_dir(configdir, sizeof(configdir));

  GtkWidget *label = dtgtk_reset_label_new(_("marker"), self,
                                           &p->filename, sizeof(p->filename));
  g->watermarks = dt_bauhaus_combobox_new(self);
  gtk_widget_set_hexpand(GTK_WIDGET(g->watermarks), TRUE);
  char *tooltip = g_strdup_printf(_("SVG watermarks in %s/watermarks or %s/watermarks"),
                                  configdir, datadir);
  gtk_widget_set_tooltip_text(g->watermarks, tooltip);
  g_free(tooltip);
  g->refresh = dtgtk_button_new(dtgtk_cairo_paint_refresh, 0, NULL);

  gtk_grid_attach(grid, label, 0, line++, 1, 1);
  gtk_grid_attach_next_to(grid, g->watermarks, label, GTK_POS_RIGHT, 1, 1);
  gtk_grid_attach_next_to(grid, g->refresh, g->watermarks, GTK_POS_RIGHT, 1, 1);

  // Simple text
  label = dt_ui_label_new(_("text"));
  g->text = dt_action_entry_new
    (DT_ACTION(self), N_("text"),
     G_CALLBACK(_text_callback), self,
     _("text string, tag: $(WATERMARK_TEXT)\n"
       "use $(NL) to insert a line break"),
     dt_conf_get_string_const("plugins/darkroom/watermark/text"));
  dt_gtkentry_setup_variables_completion(GTK_ENTRY(g->text));
  gtk_entry_set_placeholder_text(GTK_ENTRY(g->text), _("content"));
  gtk_grid_attach(grid, label, 0, line++, 1, 1);
  gtk_grid_attach_next_to(grid, g->text, label, GTK_POS_RIGHT, 2, 1);

  // Text font
  label = dtgtk_reset_label_new(_("font"), self, &p->font, sizeof(p->font));
  const char *str = dt_conf_get_string_const("plugins/darkroom/watermark/font");
  g->fontsel = gtk_font_button_new_with_font(str==NULL?"DejaVu Sans 10":str);
  GtkWidget *child =
    dt_gui_container_first_child(GTK_CONTAINER(gtk_bin_get_child(GTK_BIN(g->fontsel))));
  gtk_label_set_ellipsize(GTK_LABEL(child), PANGO_ELLIPSIZE_MIDDLE);
  gtk_widget_set_tooltip_text(g->fontsel,
                              _("text font, tags:\n$(WATERMARK_FONT_FAMILY)\n"
                                "$(WATERMARK_FONT_STYLE)\n$(WATERMARK_FONT_WEIGHT)"));
  gtk_font_button_set_show_size (GTK_FONT_BUTTON(g->fontsel), FALSE);

  gtk_grid_attach(grid, label, 0, line++, 1, 1);
  gtk_grid_attach_next_to(grid, g->fontsel, label, GTK_POS_RIGHT, 2, 1);

  // Watermark color
  const float red = dt_conf_get_float("plugins/darkroom/watermark/color_red");
  const float green = dt_conf_get_float("plugins/darkroom/watermark/color_green");
  const float blue = dt_conf_get_float("plugins/darkroom/watermark/color_blue");
  const GdkRGBA color = (GdkRGBA){.red = red, .green = green, .blue = blue, .alpha = 1.0 };

  label = dtgtk_reset_label_new(_("color"), self, &p->color, 3 * sizeof(float));
  g->colorpick = gtk_color_button_new_with_rgba(&color);
  gtk_widget_set_tooltip_text(g->colorpick, _("watermark color, tag:\n$(WATERMARK_COLOR)"));
  gtk_color_chooser_set_use_alpha(GTK_COLOR_CHOOSER(g->colorpick), FALSE);
  gtk_color_button_set_title(GTK_COLOR_BUTTON(g->colorpick), _("select watermark color"));
  g->color_picker_button = dt_color_picker_new(self, DT_COLOR_PICKER_POINT, NULL);
  gtk_widget_set_tooltip_text(GTK_WIDGET(g->color_picker_button),
                              _("pick color from image"));
  dt_action_define_iop(self, NULL, N_("pick color"),
                       g->color_picker_button, &dt_action_def_color_picker);

  gtk_grid_attach(grid, label, 0, line++, 1, 1);
  gtk_grid_attach_next_to(grid, g->colorpick, label, GTK_POS_RIGHT, 1, 1);
  gtk_grid_attach_next_to(grid, g->color_picker_button, g->colorpick, GTK_POS_RIGHT, 1, 1);

  self->widget = dt_gui_vbox(grid);

  // Add opacity/scale sliders to table
  g->opacity = dt_bauhaus_slider_from_params(self, N_("opacity"));
  dt_bauhaus_slider_set_format(g->opacity, "%");

  dt_gui_box_add(self->widget, dt_ui_section_label_new(C_("section", "placement")));

  // rotate
  g->rotate = dt_bauhaus_slider_from_params(self, "rotate");
  dt_bauhaus_slider_set_format(g->rotate, "°");
  dt_bauhaus_slider_set_factor(g->rotate, -1.f);

  // scale
  g->scale = dt_bauhaus_slider_from_params(self, N_("scale"));
  dt_bauhaus_slider_set_soft_max(g->scale, 100.0);
  dt_bauhaus_slider_set_format(g->scale, "%");

  // legacy scale on drop-down
  g->scale_base = dt_bauhaus_combobox_from_params(self, "scale_base");
  gtk_widget_set_tooltip_text
    (g->scale_base,
     _("choose how to scale the watermark\n"
       "• image: scale watermark relative to whole image\n"
       "• larger border: scale larger watermark border relative to larger image border\n"
       "• smaller border: scale larger watermark border relative to smaller image border\n"
       "• height: scale watermark height to image height\n"
       "• advanced options: choose watermark and image dimensions independently"));

  // scale image reference
  g->scale_img = dt_bauhaus_combobox_from_params(self, "scale_img");
  gtk_widget_set_tooltip_text
    (g->scale_img,
     _("reference image dimension against which to scale the watermark"));

  // scale marker reference
  g->scale_svg = dt_bauhaus_combobox_from_params(self, "scale_svg");
  gtk_widget_set_tooltip_text(g->scale_svg, _("watermark dimension to scale"));

  // Create the 3x3 gtk table toggle button table...
  GtkWidget *bat = gtk_grid_new();
  label = dtgtk_reset_label_new(_("alignment"), self, &p->alignment, sizeof(p->alignment));
  gtk_grid_attach(GTK_GRID(bat), label, 0, 0, 1, 3);
  gtk_widget_set_hexpand(label, TRUE);
  gtk_grid_set_row_spacing(GTK_GRID(bat), DT_PIXEL_APPLY_DPI(3));
  gtk_grid_set_column_spacing(GTK_GRID(bat), DT_PIXEL_APPLY_DPI(3));
  for(int i = 0; i < 9; i++)
  {
    g->align[i] = dtgtk_togglebutton_new(dtgtk_cairo_paint_alignment,
                                         (CPF_SPECIAL_FLAG << i), NULL);
    gtk_grid_attach(GTK_GRID(bat), GTK_WIDGET(g->align[i]), 1 + i%3, i/3, 1, 1);
    g_signal_connect(G_OBJECT(g->align[i]), "toggled",
                     G_CALLBACK(_alignment_callback), self);
  }

  dt_gui_box_add(self->widget, bat);

  // x/y offset
  g->x_offset = dt_bauhaus_slider_from_params(self, "xoffset");
  dt_bauhaus_slider_set_digits(g->x_offset, 3);
  g->y_offset = dt_bauhaus_slider_from_params(self, "yoffset");
  dt_bauhaus_slider_set_digits(g->y_offset, 3);

  // Let's add some tooltips and hook up some signals...
  gtk_widget_set_tooltip_text(g->opacity, _("the opacity of the watermark"));
  gtk_widget_set_tooltip_text(g->scale, _("the scale of the watermark"));
  gtk_widget_set_tooltip_text(g->rotate, _("the rotation of the watermark"));

  _refresh_watermarks(self);

  g_signal_connect(G_OBJECT(g->watermarks), "value-changed",
                   G_CALLBACK(_watermark_callback), self);
  g_signal_connect(G_OBJECT(g->refresh), "clicked",
                   G_CALLBACK(_refresh_callback), self);
  g_signal_connect(G_OBJECT(g->colorpick), "color-set",
                   G_CALLBACK(_colorpick_color_set), self);
  g_signal_connect(G_OBJECT(g->fontsel), "font-set",
                   G_CALLBACK(_fontsel_callback), self);

  DT_CONTROL_SIGNAL_CONNECT(DT_SIGNAL_METADATA_CHANGED, _metadata_changed, self);
  DT_CONTROL_SIGNAL_CONNECT(DT_SIGNAL_TAG_CHANGED, _tag_changed, self);
}

void gui_cleanup(dt_iop_module_t *self)
{
  dt_iop_watermark_gui_data_t *g = self->gui_data;
  g_list_free_full(g->watermarks_filenames, g_free);
  g->watermarks_filenames = NULL;
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
