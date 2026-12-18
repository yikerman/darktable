/*
    This file is part of darktable,
    Copyright (C) 2024-2026 darktable developers.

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
#include "common/interpolation.h"
#include "common/math.h"
#include "common/overlay.h"
#include "common/utility.h"
#include "control/control.h"
#include "develop/develop.h"
#include "develop/frame.h"
#include "develop/imageop.h"
#include "develop/imageop_gui.h"
#include "dtgtk/button.h"
#include "dtgtk/drawingarea.h"
#include "dtgtk/resetlabel.h"
#include "dtgtk/togglebutton.h"
#include "gui/accelerators.h"
#include "gui/drag_and_drop.h"
#include "gui/gtk.h"
#include "halide/cairo_over.h"
#include "iop/iop_api.h"

#include <gtk/gtk.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

DT_MODULE_INTROSPECTION(2, dt_iop_overlay_params_t)

// Compositing precision. Not exposed in the UI: every new edit uses the
// high-precision float path, while edits created before it existed are pinned
// to LEGACY by legacy_params() so their rendering never changes.
typedef enum dt_iop_overlay_compositing_t
{
  DT_OVERLAY_COMPOSITE_HQ = 0,
  DT_OVERLAY_COMPOSITE_LEGACY = 1
} dt_iop_overlay_compositing_t;

typedef enum dt_iop_overlay_base_scale_t
{
  DT_SCALE_MAINMENU_IMAGE            = 0,  // $DESCRIPTION: "image"
  DT_SCALE_MAINMENU_LARGER_BORDER    = 1,  // $DESCRIPTION: "larger border"
  DT_SCALE_MAINMENU_SMALLER_BORDER   = 2,  // $DESCRIPTION: "smaller border"
  DT_SCALE_MAINMENU_MARKERHEIGHT     = 3,  // $DESCRIPTION: "height"
  DT_SCALE_MAINMENU_ADVANCED         = 4   // $DESCRIPTION: "advanced options"
} dt_iop_overlay_base_scale_t;             // this is the first
                                           // drop-down menu, always
                                           // visible

typedef enum dt_iop_overlay_img_scale_t
{
  DT_SCALE_IMG_WIDTH                 = 1,  // $DESCRIPTION: "image width"
  DT_SCALE_IMG_HEIGHT                = 2,  // $DESCRIPTION: "image height"
  DT_SCALE_IMG_LARGER                = 3,  // $DESCRIPTION: "larger image border"
  DT_SCALE_IMG_SMALLER               = 4,  // $DESCRIPTION: "smaller image border"
} dt_iop_overlay_img_scale_t;              // advanced drop-down no. 1

typedef enum dt_iop_overlay_svg_scale_t
{
  DT_SCALE_SVG_WIDTH                 = 0,  // $DESCRIPTION: "marker width"
  DT_SCALE_SVG_HEIGHT                = 1,  // $DESCRIPTION: "marker height"
} dt_iop_overlay_svg_scale_t;              // advanced drop-down no. 1

typedef struct dt_iop_overlay_params_t
{
  /** opacity value of rendering overlay */
  float opacity; // $MIN: 0.0 $MAX: 100.0 $DEFAULT: 100.0
  /** scale value of rendering overlay */
  float scale;   // $MIN: 1.0 $MAX: 500.0 $DEFAULT: 100.0
  /** Pixel independent xoffset, 0 to 1 */
  float xoffset; // $MIN: -1.0 $MAX: 1.0, 0.001 $DEFAULT: 0.0 $DESCRIPTION: "x offset"
  /** Pixel independent yoffset, 0 to 1 */
  float yoffset; // $MIN: -1.0 $MAX: 1.0, 0.001 $DEFAULT: 0.0 $DESCRIPTION: "y offset"
  /** Alignment value 0-8 3x3 */
  int alignment; // $DEFAULT: 4
  /** Rotation **/
  float rotate;  // $MIN: -180.0 $MAX: 180.0 $DEFAULT: 0.0 $DESCRIPTION: "rotation"
  dt_iop_overlay_base_scale_t scale_base; // $DEFAULT: DT_SCALE_MAINMENU_IMAGE $DESCRIPTION: "scale on"
  dt_iop_overlay_img_scale_t scale_img; // $DEFAULT: DT_SCALE_IMG_LARGER $DESCRIPTION: "scale marker to"
  dt_iop_overlay_svg_scale_t scale_svg; // $DEFAULT: DT_SCALE_SVG_WIDTH $DESCRIPTION: "scale marker reference"
  dt_imgid_t imgid; // overlay image id $DESCRIPTION: "image id"
  char filename[1024]; // full overlay's filename
  // compositing precision, not user-settable (see dt_iop_overlay_compositing_t)
  dt_iop_overlay_compositing_t compositing; // $DEFAULT: DT_OVERLAY_COMPOSITE_HQ
  // reserved (kept to allow future fields without a version bump)
  size_t dummy1;
  int64_t dummy2;
} dt_iop_overlay_params_t;

typedef struct dt_iop_overlay_data_t
{
  dt_iop_overlay_params_t params;
  dt_dev_nested_image_t layer;
  dt_imgid_t imgid;
  dt_iop_roi_t source;
  dt_halide_cairo_t canvas;
} dt_iop_overlay_data_t;

typedef struct dt_iop_overlay_gui_data_t
{
  GtkDrawingArea *area;
  GtkWidget *align[9];                               // Alignment buttons
  GtkWidget *opacity, *scale, *x_offset, *y_offset;  // opacity, scale, xoffs, yoffs
  GtkWidget *scale_base;                             // "scale on"
  GtkWidget *scale_img;                              // scale reference of image
  GtkWidget *scale_svg;                              // scale reference of marker
  GtkWidget *rotate;
  GtkWidget *imgid;
  gboolean drop_inside;
} dt_iop_overlay_gui_data_t;

const char *name()
{
  return _("composite");
}

const char **description(dt_iop_module_t *self)
{
  return dt_iop_set_description(self,
                                _("combine the image with elements from another processed image"),
                                _("corrective and creative"),
                                _("linear, RGB, scene-referred"),
                                _("linear, RGB"),
                                _("linear, RGB, scene-referred"));
}

const char *aliases()
{
  return _("layer|stack|overlay");
}

int flags()
{
  return IOP_FLAGS_INCLUDE_IN_STYLES | IOP_FLAGS_SUPPORTS_BLENDING;
}

int default_group()
{
  return IOP_GROUP_EFFECT | IOP_GROUP_EFFECTS;
}

dt_iop_colorspace_type_t default_colorspace(dt_iop_module_t *self,
                                            dt_dev_pixelpipe_t *pipe,
                                            dt_dev_pixelpipe_iop_t *piece)
{
  return IOP_CS_RGB;
}

// stop the nested pipe at this piece's position, before colorout, so
// the overlay stays in working RGB. a self-overlay must also omit itself
static GList *_get_disabled_modules(const dt_dev_pixelpipe_iop_t *piece,
                                    const dt_imgid_t imgid)
{
  const gboolean is_current = piece->pipe->image.id == imgid;
  GList *result = NULL;
  gboolean after = FALSE;

  for(const GList *l = piece->pipe->nodes; l; l = l->next)
  {
    const dt_dev_pixelpipe_iop_t *const node = l->data;
    dt_iop_module_t *const mod = node->module;
    if((after
        && !dt_iop_module_is_gamma(mod)
        && !dt_iop_module_is_finalscale(mod)
        && !dt_iop_module_is(mod, "crop")
        && !dt_iop_module_is(mod, "ashift"))
       || (is_current
           && (dt_iop_module_is(mod, "overlay") || dt_iop_module_is(mod, "enlargecanvas"))))
      result = g_list_prepend(result, mod->op);

    if(node == piece) after = TRUE;
  }

  if(darktable.unmuted & (DT_DEBUG_PARAMS | DT_DEBUG_PIPE))
  {
    char *buf = g_malloc0(PATH_MAX);
    for(GList *m = result; m; m = g_list_next(m))
    {
      const char *mod = (char *)(m->data);
      g_strlcat(buf, mod, PATH_MAX);
      g_strlcat(buf, " ", PATH_MAX);
    }
    dt_print_pipe(DT_DEBUG_PARAMS | DT_DEBUG_PIPE, "module_filter_out",
          piece->pipe, piece->module, NULL, NULL,
          "%s", buf);
    g_free(buf);
  }

  return result;
}

static void _module_remove_callback(gpointer instance,
                                    dt_iop_module_t *self,
                                    const gpointer user_data)
{
  if(!self || self != user_data) return;
  const dt_iop_overlay_params_t *p = self->params;

  if(dt_is_valid_imgid(p->imgid))
    dt_overlay_remove(self->dev->image_storage.id, p->imgid);
}

static void _release_device(dt_dev_pixelpipe_iop_t *piece)
{
  dt_iop_overlay_data_t *const d = piece->data;
  dt_halide_cairo_clear(&d->canvas);
}

static void _clear_layer(dt_iop_overlay_data_t *d)
{
  dt_halide_cairo_clear(&d->canvas);
  dt_halide_free(d->layer.pixels);
  d->layer = (dt_dev_nested_image_t){ 0 };
}

static gboolean _render_layer(const dt_dev_pixelpipe_iop_t *piece, const dt_imgid_t imgid,
                              dt_dev_nested_image_t *layer)
{
  // dropped images are checked for cycles, imported histories need not be.
  // nested pipes run synchronously on this thread
  static GPrivate ancestors = G_PRIVATE_INIT(NULL);
  const dt_image_t *const parent = &piece->pipe->image;
  GSList path = { GINT_TO_POINTER(parent->id), g_private_get(&ancestors) };
  if(g_slist_find(path.next, GINT_TO_POINTER(imgid))) return FALSE;

  const dt_iop_overlay_data_t *const d = piece->data;
  const gboolean legacy = d->params.compositing == DT_OVERLAY_COMPOSITE_LEGACY;

  // scale-dependent modules must see the same size at every host zoom.
  // only the float path turns the storage box to match the source orientation
  int width = parent->width;
  int height = parent->height;
  if(!legacy && width != height)
  {
    int ow = 0, oh = 0;
    dt_image_get_final_size(imgid, &ow, &oh);
    if(ow > 0 && oh > 0 && ow != oh && (oh > ow) != (height > width))
    {
      width = parent->height;
      height = parent->width;
    }
  }

  g_private_set(&ancestors, &path);
  const gboolean ok = dt_dev_nested_image(layer, imgid, width, height, _get_disabled_modules(piece, imgid));
  g_private_set(&ancestors, path.next);
  return ok;
}

static void _resolve_overlay(dt_dev_pixelpipe_iop_t *piece, const dt_iop_buffer_dsc_t *input)
{
  dt_iop_overlay_data_t *const d = piece->data;
  const dt_iop_overlay_params_t *const p = &d->params;

  // reimporting a removed image gives it a new id
  dt_imgid_t imgid = p->imgid;
  if(dt_is_valid_imgid(imgid) && !dt_image_exists(imgid))
    imgid = dt_image_get_id_full_path(p->filename);
  if(dt_pipe_is_full(piece->pipe))
    piece->plan.info = g_bytes_new(&imgid, sizeof(imgid));
  if(!dt_is_valid_imgid(imgid) || p->opacity == 0.f) goto unavailable;

  if(piece->pipe->nocache) _clear_layer(d);
  d->imgid = imgid;
  const dt_hash_t previous = d->layer.key;
  d->layer.target = piece->pipe->halide;
  if(!_render_layer(piece, imgid, &d->layer)) goto unavailable;
  if(!d->layer.key || previous != d->layer.key || p->compositing != DT_OVERLAY_COMPOSITE_LEGACY)
    _release_device(piece);
  if(!d->layer.key) piece->pipe->missing_input = TRUE;
  const halide_dimension_t *const shape = d->layer.pixels->shape;
  d->source = (dt_iop_roi_t){ 0, 0, shape[0].extent, shape[1].extent, 1.f };
  return;

unavailable:
  _clear_layer(d);
}

// Placement geometry shared by the HQ (float) and legacy (Cairo) compositors.
// All of this math is identical between the two paths; only the final
// resampling/blend differs.
typedef struct _overlay_geometry_t
{
  float scale;  // net scale, including roi_out->scale and the user scale
  float tx, ty; // image-space translation (x/y offset folded in), pre roi_out->scale
  float cX, cY; // rotation centre, in output (device) pixels
} _overlay_geometry_t;

static _overlay_geometry_t _overlay_compute_geometry(const dt_dev_pixelpipe_iop_t *piece,
                                                     const dt_iop_roi_t *const roi_out,
                                                     const float angle)
{
  const dt_iop_overlay_data_t *const d = piece->data;
  const dt_iop_overlay_params_t *const data = &d->params;
  const dt_iop_roi_t dimension = d->source;

  const float iw     = piece->buf_in.width;
  const float ih     = piece->buf_in.height;
  const float uscale = data->scale / 100.0f;

  float wbase, hbase, scale, sbase;
  const float larger = dimension.width > dimension.height
    ? (float)dimension.width : (float)dimension.height;

  switch(data->scale_base)
  {
    case DT_SCALE_MAINMENU_LARGER_BORDER:
      sbase = wbase = hbase = (iw > ih) ? iw : ih;
      scale = sbase / larger;
      break;
    case DT_SCALE_MAINMENU_SMALLER_BORDER:
      sbase = wbase = hbase = (iw < ih) ? iw : ih;
      scale = sbase / larger;
      break;
    case DT_SCALE_MAINMENU_MARKERHEIGHT:
      wbase = iw; sbase = hbase = ih;
      scale = sbase / dimension.height;
      break;
    case DT_SCALE_MAINMENU_ADVANCED:
      wbase = iw; hbase = ih;
      if(data->scale_img == DT_SCALE_IMG_WIDTH)
      {
        sbase = iw;
        scale = (data->scale_svg == DT_SCALE_SVG_WIDTH)
          ? sbase / dimension.width : sbase / dimension.height;
      }
      else if(data->scale_img == DT_SCALE_IMG_HEIGHT)
      {
        sbase = ih;
        scale = (data->scale_svg == DT_SCALE_SVG_WIDTH)
          ? sbase / dimension.width : sbase / dimension.height;
      }
      else if(data->scale_img == DT_SCALE_IMG_LARGER)
      {
        sbase = (iw > ih) ? iw : ih;
        scale = (data->scale_svg == DT_SCALE_SVG_WIDTH)
          ? sbase / dimension.width : sbase / dimension.height;
      }
      else
      {
        sbase = (iw < ih) ? iw : ih;
        scale = (data->scale_svg == DT_SCALE_SVG_WIDTH)
          ? sbase / dimension.width : sbase / dimension.height;
      }
      break;
    case DT_SCALE_MAINMENU_IMAGE:
    default:
      wbase = iw; hbase = ih;
      scale = (dimension.width > dimension.height)
        ? iw / dimension.width : ih / dimension.height;
  }

  scale *= roi_out->scale;
  scale *= uscale;

  float svg_width, svg_height;
  gboolean svg_calc_heightfromwidth;
  float svg_calc_base;

  switch(data->scale_base)
  {
    case DT_SCALE_MAINMENU_LARGER_BORDER:
      svg_calc_base = ((iw > ih) ? iw : ih) * uscale;
      svg_calc_heightfromwidth = (dimension.width > dimension.height);
      break;
    case DT_SCALE_MAINMENU_SMALLER_BORDER:
      svg_calc_base = ((iw < ih) ? iw : ih) * uscale;
      svg_calc_heightfromwidth = (dimension.width > dimension.height);
      break;
    case DT_SCALE_MAINMENU_MARKERHEIGHT:
      svg_calc_base = ih * uscale;
      svg_calc_heightfromwidth = FALSE;
      break;
    case DT_SCALE_MAINMENU_ADVANCED:
      if(data->scale_img == DT_SCALE_IMG_WIDTH)
      {
        svg_calc_base = iw * uscale;
        svg_calc_heightfromwidth = (data->scale_svg == DT_SCALE_SVG_WIDTH);
      }
      else if(data->scale_img == DT_SCALE_IMG_HEIGHT)
      {
        svg_calc_base = ih * uscale;
        svg_calc_heightfromwidth = (data->scale_svg == DT_SCALE_SVG_WIDTH);
      }
      else if(data->scale_img == DT_SCALE_IMG_LARGER)
      {
        svg_calc_base = ((iw > ih) ? iw : ih) * uscale;
        svg_calc_heightfromwidth = (data->scale_svg == DT_SCALE_SVG_WIDTH);
      }
      else
      {
        svg_calc_base = ((iw < ih) ? iw : ih) * uscale;
        svg_calc_heightfromwidth = (data->scale_svg == DT_SCALE_SVG_WIDTH);
      }
      break;
    case DT_SCALE_MAINMENU_IMAGE:
    default:
      if(dimension.width > dimension.height)
      {
        svg_calc_base = iw * uscale;
        svg_calc_heightfromwidth = TRUE;
      }
      else
      {
        svg_calc_base = ih * uscale;
        svg_calc_heightfromwidth = FALSE;
      }
  }

  if(svg_calc_heightfromwidth)
  {
    svg_width  = svg_calc_base;
    svg_height = dimension.height * (svg_width / dimension.width);
  }
  else
  {
    svg_height = svg_calc_base;
    svg_width  = dimension.width * (svg_height / dimension.height);
  }

  const float bb_width  = fabsf(svg_width * cosf(angle)) + fabsf(svg_height * sinf(angle));
  const float bb_height = fabsf(svg_width * sinf(angle)) + fabsf(svg_height * cosf(angle));
  const float bX = bb_width  / 2.0f - svg_width  / 2.0f;
  const float bY = bb_height / 2.0f - svg_height / 2.0f;

  float ty = 0.f, tx = 0.f;
  if(data->alignment >= 0 && data->alignment < 3)
    ty = bY;
  else if(data->alignment >= 3 && data->alignment < 6)
    ty = (ih / 2.0f) - (svg_height / 2.0f);
  else if(data->alignment >= 6 && data->alignment < 9)
    ty = ih - svg_height - bY;

  if(data->alignment == 0 || data->alignment == 3 || data->alignment == 6)
    tx = bX;
  else if(data->alignment == 1 || data->alignment == 4 || data->alignment == 7)
    tx = (iw / 2.0f) - (svg_width / 2.0f);
  else if(data->alignment == 2 || data->alignment == 5 || data->alignment == 8)
    tx = iw - svg_width - bX;

  tx += data->xoffset * wbase;
  ty += data->yoffset * hbase;

  _overlay_geometry_t geo;
  geo.scale = scale;
  geo.tx = tx;
  geo.ty = ty;
  // Centre of rotation, in output (device) pixels. Matches the Cairo chain:
  //   translate(-roi_in) · translate(t*scale) · translate(c) · rotate · translate(-c) · scale
  geo.cX = svg_width / 2.0f * roi_out->scale;
  geo.cY = svg_height / 2.0f * roi_out->scale;
  return geo;
}

// how far, in output pixels, the picture under this overlay sits from where
// the overlay is placed. at a reduced scale the orientation module copies the
// scaled pixels mirrored about the last scaled pixel, which is not the full
// size image's last pixel: on a mirrored axis the picture comes out up to a
// pixel away from the full size render scaled down. flip's transform says where
// its pixels go, and flip maps its input frame onto its output frame, so its
// lowest transformed corner is that shift. the modules between flip and this
// one carry it on (a crop moves it along, a rotation turns it).
// flip is asked at this run's scale: its processed_roi_out keeps the scale of
// the run that last computed it, not of one served from the pixelpipe cache.
// the preview pipe is left alone: there flip's transform mirrors points about
// the full pipe's image, not its own pixels (see _mirror() in flip.c)
static void _picture_shift(const dt_dev_pixelpipe_iop_t *piece,
                           const float scale,
                           float *dx,
                           float *dy)
{
  *dx = *dy = 0.0f;
  if(!piece->pipe) return;

  // a point of flip's output and the same point moved by the shift, in the
  // full size coordinates of the transforms (aligned: several modules'
  // distort_transform() assume it)
  float DT_ALIGNED_ARRAY v[4] = { 0.0f };
  gboolean found = FALSE;
  for(const GList *l = piece->pipe->nodes; l; l = g_list_next(l))
  {
    dt_dev_pixelpipe_iop_t *p = l->data;
    if(p == piece) break;
    // past finalscale the pipe runs at another scale than flip did
    if(found && p->enabled && dt_iop_module_is_finalscale(p->module)) return;
    // the same pieces as _dev_distort_transform_locked() in develop.c
    if(!dt_dev_pixelpipe_piece_active(p) || !p->data || !p->module->distort_transform)
      continue;

    if(found)
    {
      p->module->distort_transform(p->module, p, v, 2);
      continue;
    }
    if(!dt_iop_module_is(p->module, "flip") || p->iscale > 1.0f) continue;

    dt_dev_pixelpipe_iop_t at = *p;
    at.processed_roi_out.scale = scale;
    float DT_ALIGNED_ARRAY c[4] = { 0.0f, 0.0f, p->buf_in.width - 1.0f, p->buf_in.height - 1.0f };
    p->module->distort_transform(p->module, &at, c, 2);
    const float sx = MIN(c[0], c[2]);
    const float sy = MIN(c[1], c[3]);
    if(sx == 0.0f && sy == 0.0f) return;

    v[0] = 0.5f * p->buf_out.width;
    v[1] = 0.5f * p->buf_out.height;
    v[2] = v[0] + sx;
    v[3] = v[1] + sy;
    found = TRUE;
  }

  if(found)
  {
    *dx = (v[2] - v[0]) * scale;
    *dy = (v[3] - v[1]) * scale;
  }
}

static gboolean _host_layer(const dt_dev_pixelpipe_iop_t *piece)
{
  dt_iop_overlay_data_t *const d = piece->data;
  if(dt_halide_host(d->layer.pixels)) return TRUE;

  // after device loss the source may have changed. Accept a replay only
  // when its decode and complete nested plan still identify the same input
  dt_dev_nested_image_t retry = { .target = dt_halide_backend(NULL) };
  if(!d->layer.key || !_render_layer(piece, d->imgid, &retry) || retry.key != d->layer.key)
  {
    dt_halide_free(retry.pixels);
    return FALSE;
  }
  _clear_layer(d);
  d->layer = retry;
  return TRUE;
}

static int _process_legacy(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call,
                           const _overlay_geometry_t geo, const float angle, const float opacity)
{
  dt_iop_overlay_data_t *const d = piece->data;
  const float scale = piece->processed_roi_out.scale;
  const dt_halide_cairo_layout_t layout = {
    .x = geo.tx * scale, .y = geo.ty * scale, .cx = geo.cX, .cy = geo.cY,
    .angle = angle, .scale = geo.scale, .grid_scale = scale
  };
  if(!dt_halide_cairo_matches(&d->canvas, call, layout))
  {
    if(!_host_layer(piece)) return halide_error_code_copy_to_host_failed;
    const float *const host = (const float *)d->layer.pixels->buffer.host;
    cairo_surface_t *const packed = dt_frame_pack(host, d->source.width, d->source.height);
    if(!packed) return halide_error_code_out_of_memory;
    dt_pthread_mutex_lock(&darktable.plugin_threadsafe);
    const cairo_status_t status = dt_halide_cairo_draw(&d->canvas, call, layout, packed, 0.f, FALSE);
    dt_pthread_mutex_unlock(&darktable.plugin_threadsafe);
    cairo_surface_destroy(packed);
    if(status != CAIRO_STATUS_SUCCESS)
    {
      dt_print(DT_DEBUG_ALWAYS, "[overlay] cairo surface error: %s", cairo_status_to_string(status));
      return call->backend->copy_window(call->input, 0, 0, call->output);
    }
  }
  return dt_halide_cairo_over(call, &d->canvas, opacity);
}

int process_halide(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  const dt_iop_overlay_data_t *const d = piece->data;
  const float opacity = d->params.opacity / 100.f;
  if(!d->layer.pixels)
    return call->backend->copy_window(call->input, 0, 0, call->output);

  const dt_iop_roi_t *const roi = &piece->processed_roi_out;
  const float angle = deg2radf(-d->params.rotate);
  const _overlay_geometry_t geo = _overlay_compute_geometry(piece, roi, angle);
  if(d->params.compositing == DT_OVERLAY_COMPOSITE_LEGACY)
    return _process_legacy(piece, call, geo, angle, opacity);
  if(!dt_halide_on_device(call->backend) && !_host_layer(piece))
    return halide_error_code_copy_to_host_failed;

  const int w = d->source.width, h = d->source.height;
  const float scale = fminf(geo.scale, 1.f);
  const int mw = roundf(w * scale), mh = roundf(h * scale);
  // the original compositor omits layers too small for its mirrored bicubic taps
  if(mw < 3 || mh < 3)
    return call->backend->copy_window(call->input, 0, 0, call->output);

  dt_halide_buffer_t *const layer = d->layer.pixels;

  int err = 0;
  dt_halide_buffer_t *mip = NULL;
  if(mw != w || mh != h)
  {
    // the Lanczos prefilter uses the rounded horizontal scale on both axes
    const dt_iop_roi_t grid = { 0, 0, mw, mh, (float)mw / w };
    mip = dt_halide_alloc(call->backend, &grid);
    if(!mip) return halide_error_code_out_of_memory;
    const dt_halide_call_t down = { call->backend, &layer->buffer, &mip->buffer };
    err = dt_interpolation_resample_halide(dt_interpolation_new(DT_INTERPOLATION_LANCZOS3),
                                           &down, &d->source, &grid);
  }

  if(!err)
  {
    float dx, dy;
    _picture_shift(piece, roi->scale, &dx, &dy);
    err = call->backend->overlay(call->input, mip ? &mip->buffer : &layer->buffer,
                                 geo.tx * roi->scale + dx, geo.ty * roi->scale + dy, geo.cX, geo.cY,
                                 cosf(angle), sinf(angle), (float)mw / w / geo.scale,
                                 (float)mh / h / geo.scale, opacity, call->output);
  }
  dt_halide_free(mip);
  return err;
}

static gboolean _draw_thumb(GtkWidget *area,
                            cairo_t *crf,
                            const dt_iop_module_t *self)
{
  const dt_iop_overlay_gui_data_t *g = self->gui_data;
  const dt_iop_overlay_params_t *p = self->params;

  GtkAllocation allocation;
  gtk_widget_get_allocation(area, &allocation);
  const int width = allocation.width;
  const int height = allocation.height;

  if(dt_is_valid_imgid(p->imgid))
  {
    cairo_surface_t *surf = NULL;
    const dt_view_surface_value_t res =
      dt_view_image_get_surface(p->imgid, width, height, &surf, TRUE);

    if(res == DT_VIEW_SURFACE_OK)
    {
      // compute dx/dy to center thumb on the area
      const int img_width = cairo_image_surface_get_width(surf);
      const int img_height = cairo_image_surface_get_height(surf);

      int dx = 0;
      int dy = 0;

      if(img_width > img_height)
        dy = (height - img_height) / 2;
      else
        dx = (width - img_width) / 2;

      dt_gui_gtk_set_source_rgb(crf, DT_GUI_COLOR_THUMBNAIL_BG);
      cairo_paint(crf);
      cairo_set_source_surface(crf, surf, dx, dy);
      cairo_paint(crf);
    }
  }
  else
  {
    dt_gui_gtk_set_source_rgb(crf, DT_GUI_COLOR_BG);
    cairo_set_line_width(crf, 3.0);
    cairo_rectangle(crf, 0.0, 0.0, width, height);
    if(g->drop_inside)
    {
      cairo_fill(crf);
    }
    cairo_move_to(crf, 0.0, 0.0);
    cairo_line_to(crf, width, height);
    cairo_move_to(crf, 0.0, height);
    cairo_line_to(crf, width, 0.0);
    cairo_stroke(crf);

    PangoFontDescription *desc = dt_gui_get_font();
    pango_font_description_set_weight(desc, PANGO_WEIGHT_BOLD);
    pango_font_description_set_absolute_size(desc, DT_PIXEL_APPLY_DPI(12) * PANGO_SCALE);
    PangoLayout *layout = pango_cairo_create_layout(crf);
    pango_layout_set_font_description(layout, desc);
    // TRANSLATORS: This text must be very narrow, check in the GUI that it is not truncated
    pango_layout_set_text(layout, _("drop\nimage\nfrom filmstrip\nhere"), -1);

    PangoRectangle ink;
    pango_layout_get_pixel_extents(layout, &ink, NULL);

    dt_gui_gtk_set_source_rgb(crf, DT_GUI_COLOR_LIGHTTABLE_FONT);
    cairo_move_to(crf,
                  (width - ink.width) / 2.0,
                  (height - ink.height) / 2.0);
    pango_cairo_show_layout(crf, layout);
    pango_font_description_free(desc);
    g_object_unref(layout);
  }
  return FALSE;
}

static void _alignment_callback(const GtkWidget *tb, dt_iop_module_t *self)
{
  const dt_iop_overlay_gui_data_t *g = self->gui_data;

  DT_GUARD_GUI_UPDATE();
  dt_iop_overlay_params_t *p = self->params;

  int index = -1;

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

int legacy_params(dt_iop_module_t *self,
                  const void *const old_params,
                  const int old_version,
                  void **new_params,
                  int32_t *new_params_size,
                  int *new_version)
{
  if(old_version == 1)
  {
    // v1 had no compositing option: it always used the 8-bit Cairo path.
    // Migrate to LEGACY so existing edits keep their original appearance.
    typedef struct dt_iop_overlay_params_v1_t
    {
      float opacity;
      float scale;
      float xoffset;
      float yoffset;
      int alignment;
      float rotate;
      dt_iop_overlay_base_scale_t scale_base;
      dt_iop_overlay_img_scale_t scale_img;
      dt_iop_overlay_svg_scale_t scale_svg;
      dt_imgid_t imgid;
      char filename[1024];
      size_t dummy0;
      size_t dummy1;
      int64_t dummy2;
    } dt_iop_overlay_params_v1_t;

    const dt_iop_overlay_params_v1_t *o = old_params;
    dt_iop_overlay_params_t *n = calloc(1, sizeof(dt_iop_overlay_params_t));

    n->opacity = o->opacity;
    n->scale = o->scale;
    n->xoffset = o->xoffset;
    n->yoffset = o->yoffset;
    n->alignment = o->alignment;
    n->rotate = o->rotate;
    n->scale_base = o->scale_base;
    n->scale_img = o->scale_img;
    n->scale_svg = o->scale_svg;
    n->imgid = o->imgid;
    dt_strlcpy_fixed_to_fixed(n->filename, sizeof(n->filename),
                              o->filename, sizeof(o->filename));
    n->compositing = DT_OVERLAY_COMPOSITE_LEGACY;
    n->dummy1 = 0;
    n->dummy2 = 0;

    *new_params = n;
    *new_params_size = sizeof(dt_iop_overlay_params_t);
    *new_version = 2;
    return 0;
  }
  return 1;
}

void commit_params(dt_iop_module_t *self,
                   dt_iop_params_t *p1,
                   dt_dev_pixelpipe_t *pipe,
                   dt_dev_pixelpipe_iop_t *piece)
{
  dt_iop_overlay_data_t *const d = piece->data;
  if(!piece->enabled) _clear_layer(d);
  d->params = *(const dt_iop_overlay_params_t *)p1;
  // stored params need not terminate the file name
  d->params.filename[sizeof(d->params.filename) - 1] = '\0';
}

void init_pipe(dt_iop_module_t *self,
               dt_dev_pixelpipe_t *pipe,
               dt_dev_pixelpipe_iop_t *piece)
{
  dt_iop_overlay_data_t *const d = calloc(1, sizeof(*d));
  piece->data = d;
  piece->region = DT_DEV_REGION_POINTWISE;
  piece->resolve = _resolve_overlay;
  piece->release_device = _release_device;
  piece->resolved = &d->layer.key;
  piece->resolved_size = sizeof(d->layer.key);
}

void cleanup_pipe(dt_iop_module_t *self,
                  dt_dev_pixelpipe_t *pipe,
                  dt_dev_pixelpipe_iop_t *piece)
{
  dt_iop_overlay_data_t *const d = piece->data;
  _clear_layer(d);
  free(d);
  piece->data = NULL;
}

void gui_update(dt_iop_module_t *self)
{
  const dt_iop_overlay_gui_data_t *g = self->gui_data;
  dt_iop_overlay_params_t *p = self->params;

  // the GUI handlers read the stored file name as a C string
  p->filename[sizeof(p->filename) - 1] = '\0';

  for(int i = 0; i < 9; i++)
  {
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->align[i]), FALSE);
  }
  if(p->alignment >= 0 && p->alignment < 9)
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->align[p->alignment]), TRUE);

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

  gtk_widget_queue_draw(GTK_WIDGET(g->area));
}

void reload_defaults(dt_iop_module_t *self)
{
  dt_iop_overlay_params_t *p = self->params;

  if(self->dev->gui_attached && dt_is_valid_imgid(p->imgid))
    dt_overlay_remove(self->dev->image_storage.id, p->imgid);

  p->imgid = NO_IMGID;
}

void gui_reset(dt_iop_module_t *self)
{
  const dt_iop_overlay_gui_data_t *g = self->gui_data;
  dt_iop_overlay_params_t *p = self->params;
  if(dt_is_valid_imgid(p->imgid))
    dt_overlay_remove(self->dev->image_storage.id, p->imgid);

  p->imgid = NO_IMGID;
  gtk_widget_queue_draw(GTK_WIDGET(g->area));
}

void gui_changed(dt_iop_module_t *self,
                 GtkWidget *w,
                 void *previous)
{
  const dt_iop_overlay_gui_data_t *g = self->gui_data;
  const dt_iop_overlay_params_t *p = self->params;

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

  gtk_widget_queue_draw(GTK_WIDGET(g->area));

  dt_dev_add_history_item(darktable.develop, self, TRUE);
}

static gboolean _set_overlay(dt_iop_module_t *self, const dt_imgid_t imgid)
{
  const dt_iop_overlay_gui_data_t *const g = self->gui_data;
  dt_iop_overlay_params_t *const p = self->params;
  const dt_imgid_t target = self->dev->image_storage.id;
  if(dt_overlay_used_by(imgid, target))
  {
    dt_control_log
      (_("cannot use image %d as an overlay"
         " as it is using the current image as an overlay, directly or indirectly"), imgid);
    return FALSE;
  }

  if(dt_is_valid_imgid(p->imgid))
    dt_overlay_remove(target, p->imgid);
  p->imgid = imgid;
  dt_overlay_record(target, imgid);

  // the entire params buffer contributes to the hash
  memset(p->filename, 0, sizeof(p->filename));
  dt_image_full_path(imgid, p->filename, sizeof(p->filename), NULL);
  dt_dev_add_history_item(self->dev, self, TRUE);
  dt_control_queue_redraw_center();
  gtk_widget_queue_draw(GTK_WIDGET(g->area));
  return TRUE;
}

static void _ui_pipe_done(gpointer instance, dt_iop_module_t *self)
{
  const dt_iop_overlay_gui_data_t *const g = self->gui_data;
  dt_iop_overlay_params_t *const p = self->params;
  dt_imgid_t imgid;
  if(!g || !self->enabled || DT_IN_GUI_UPDATE()
     || !dt_dev_pixelpipe_read_result(self, &imgid, sizeof(imgid)))
    return;

  if(dt_is_valid_imgid(p->imgid) && !dt_is_valid_imgid(imgid))
  {
    gchar *const tooltip = g_strdup_printf(_("overlay image missing from database\n\n'%s'"), p->filename);
    gtk_widget_set_tooltip_text(GTK_WIDGET(g->area), tooltip);
    g_free(tooltip);
    dt_control_log(_("image %d does not exist"), p->imgid);
    return;
  }
  gtk_widget_set_tooltip_text(GTK_WIDGET(g->area), NULL);

  if(dt_is_valid_imgid(p->imgid) && dt_is_valid_imgid(imgid) && imgid != p->imgid
     && dt_image_get_id_full_path(p->filename) == imgid)
    _set_overlay(self, imgid);
}

static void _drag_and_drop_received(GtkWidget *widget,
                                    GdkDragContext *context,
                                    gint x,
                                    gint y,
                                    const GtkSelectionData *selection_data,
                                    const guint target_type,
                                    const guint time,
                                    dt_iop_module_t *self)
{
  gboolean success = FALSE;
  if(selection_data && target_type == DND_TARGET_IMGID
     && gtk_selection_data_get_length(selection_data) >= (int)sizeof(dt_imgid_t))
  {
    const dt_imgid_t *const imgs = (const dt_imgid_t *)gtk_selection_data_get_data(selection_data);
    success = _set_overlay(self, imgs[0]);
  }
  gtk_drag_finish(context, success, FALSE, time);
}

static gboolean _on_drag_motion(GtkWidget *widget,
                                GdkDragContext *dc,
                                gint x,
                                gint y,
                                guint time,
                                const dt_iop_module_t *self)
{
  dt_iop_overlay_gui_data_t *g = self->gui_data;

  g->drop_inside = TRUE;
  gtk_widget_queue_draw(widget);
  return TRUE;
}

static void _on_drag_leave(GtkWidget *widget,
                           GdkDragContext *dc,
                           guint time,
                           const dt_iop_module_t *self)
{
  dt_iop_overlay_gui_data_t *g = self->gui_data;

  g->drop_inside = FALSE;
  gtk_widget_queue_draw(widget);
}

void gui_init(dt_iop_module_t *self)
{
  dt_iop_overlay_gui_data_t *g = IOP_GUI_ALLOC(overlay);
  dt_iop_overlay_params_t *p = self->params;

  GtkGrid *grid = GTK_GRID(gtk_grid_new());
  gtk_grid_set_row_spacing(grid, DT_BAUHAUS_SPACE);
  gtk_grid_set_column_spacing(grid, DT_PIXEL_APPLY_DPI(10));
  int line = 0;

  g->area = GTK_DRAWING_AREA(dtgtk_drawing_area_new_with_height(0));
  g_signal_connect(G_OBJECT(g->area), "draw", G_CALLBACK(_draw_thumb), self);
  gtk_widget_set_size_request(GTK_WIDGET(g->area), 150, 150);
  gtk_grid_attach(grid, GTK_WIDGET(g->area), 0, line++, 1, 2);

  gtk_widget_grab_focus(GTK_WIDGET(g->area));

  gtk_drag_dest_set
    (GTK_WIDGET(g->area),  /* widget that will accept a drop */
     GTK_DEST_DEFAULT_ALL, /* default actions for dest on DnD */
     target_list_all,      /* lists of target to support */
     n_targets_all,        /* size of list */
     GDK_ACTION_MOVE       /* what to do with data after dropped */
     );

  g_signal_connect(GTK_WIDGET(g->area),
                   "drag-data-received", G_CALLBACK(_drag_and_drop_received), self);
  g_signal_connect(GTK_WIDGET(g->area),
                   "drag-motion", G_CALLBACK(_on_drag_motion), self);
  g_signal_connect(GTK_WIDGET(g->area),
                   "drag-leave", G_CALLBACK(_on_drag_leave), self);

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
     _("choose how to scale the overlay\n"
       "• image: scale overlay relative to whole image\n"
       "• larger border: scale larger overlay border relative to larger image border\n"
       "• smaller border: scale larger overlay border relative to smaller image border\n"
       "• height: scale overlay height to image height\n"
       "• advanced options: choose overlay and image dimensions independently"));

  // scale image reference
  g->scale_img = dt_bauhaus_combobox_from_params(self, "scale_img");
  gtk_widget_set_tooltip_text
    (g->scale_img,
     _("reference image dimension against which to scale the overlay"));

  // scale marker reference
  g->scale_svg = dt_bauhaus_combobox_from_params(self, "scale_svg");
  gtk_widget_set_tooltip_text(g->scale_svg, _("overlay dimension to scale"));

  // Create the 3x3 gtk table toggle button table...
  GtkWidget *bat = gtk_grid_new();
  GtkWidget *label = dtgtk_reset_label_new(_("alignment"),
                                           self, &p->alignment, sizeof(p->alignment));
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
  gtk_widget_set_tooltip_text(g->opacity, _("the opacity of the overlay"));
  gtk_widget_set_tooltip_text(g->scale, _("the scale of the overlay"));
  gtk_widget_set_tooltip_text(g->rotate, _("the rotation of the overlay"));

  DT_CONTROL_SIGNAL_HANDLE(DT_SIGNAL_DEVELOP_MODULE_REMOVE, _module_remove_callback);
  DT_CONTROL_SIGNAL_HANDLE(DT_SIGNAL_DEVELOP_UI_PIPE_FINISHED, _ui_pipe_done);
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
