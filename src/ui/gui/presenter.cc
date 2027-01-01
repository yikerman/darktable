/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/presenter.hpp"
#include "runtime/frame_output.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/desktop/input.h"
#include "ui/gui/presenter_wayland.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace dt
{
pixel_point
canvas_transform::forward (point_in<space::shown> p) const
{
  return { origin.x + (p.x - bounds.x + .5) * scale,
           origin.y + (p.y - bounds.y + .5) * scale };
}

point_in<space::shown>
canvas_transform::reverse (pixel_point p) const
{
  return { bounds.x + (p.x - origin.x) / scale - .5,
           bounds.y + (p.y - origin.y) / scale - .5 };
}

std::optional<edit_projection>
canvas_frame::project (instance_id id) const
{
  if (!original)
    return {};
  return project_instance (image->frame->projection, *image->request, id);
}

struct canvas_state
{
  std::shared_ptr<render_view> view;
  std::shared_ptr<const view_frame> displayed;
  gtk::owned<GdkTexture> texture{}, retained{};
  std::shared_ptr<const render_frame> presented{};
  graphene_rect_t retained_area{};
  std::shared_ptr<const decoded_image> original{};
  std::function<void ()> refresh;
  std::function<void (double)> scale_changed{};
  gtk::connection density{};
  canvas_claim *owner = nullptr;
  struct grab
  {
    pointer_sample point;
    canvas_frame frame;
  };
  std::optional<grab> held; // the drag the owner took
#ifdef DT_WAYLAND
  std::unique_ptr<wayland_layer>
      layer; // while mapped, where the compositor converts
  std::optional<gtk::wakeup> prepare{};
#endif
  bool assessment = false, bypass = false;
  gtk::weak<GtkLabel> hinter{};
  std::string hint{}, fallback{};

  void
  show_hint () const
  {
    if (hinter)
      {
        if (hint.empty () || bypass)
          gtk_label_set_text (hinter.get (), fallback.c_str ());
        else
          gtk_label_set_markup (hinter.get (), hint.c_str ());
      }
  }

  canvas_options options{};
  std::function<void ()> moved{};
  std::function<void (GtkSnapshot *, const canvas_frame &)> overlay{};
  double
  border (double width, double height) const
  {
    const double size = std::min (width, height);
    return assessment ? std::floor (options.border * size)
                      : std::min (double (options.margin), (size - 1) * .5);
  }

  bool panning = false;
  canvas_zoom zoom{};
  pixel_point center{},
      initial{}; // relative to the image center, in image units
  pixel_point start{};
  gtk::weak<GtkWidget> obstruction{};
  double held_left = 0, held_right = 0;

  ~canvas_state () { hide (); }

  std::shared_ptr<const canvas_tool>
  tool () const
  {
    static const auto none = std::make_shared<const canvas_tool> ();
    return owner ? owner->tool : none;
  }

  void
  prepare_layer () const
  {
#ifdef DT_WAYLAND
    if (prepare)
      (*prepare) ();
#endif
  }

  void
  hide ()
  {
    if (view)
      view->hide ();
#ifdef DT_WAYLAND
    if (layer)
      layer->hide ();
#endif
    presented.reset ();
    displayed.reset ();
    texture.reset ();
  }
};

namespace
{
struct DtCanvas
{
  GtkWidget parent;
};

using DtCanvasClass = GtkWidgetClass;
G_DEFINE_FINAL_TYPE (DtCanvas, dt_canvas, GTK_TYPE_WIDGET)

static canvas_state &
_state (GtkWidget *widget)
{
  return *gtk::attached<canvas_state> (widget);
}

static std::optional<canvas_frame>
_frame (GtkWidget *widget)
{
  const auto map = canvas_mapping (widget);
  if (!map)
    return {};
  const auto &state = _state (widget);
  return canvas_frame{ *map, state.displayed, state.original };
}

static const auto &
_tool_drag (const canvas_tool &tool, pointer_sample point)
{
  return point.button == GDK_BUTTON_SECONDARY ? tool.secondary_drag
                                              : tool.drag;
}

static void
_refresh (GtkWidget *widget)
{
  // the refresh can bind the canvas again
  if (const auto refresh = _state (widget).refresh)
    refresh ();
}
}

namespace
{
// the parent takes the floating reference on success
struct discard_floating
{
  void
  operator() (GtkWidget *widget) const noexcept
  {
    gtk::hold (widget).reset ();
  }
};

struct DtSnapshotArea
{
  GtkDrawingArea parent;
};
using DtSnapshotAreaClass = GtkDrawingAreaClass;
G_DEFINE_FINAL_TYPE (DtSnapshotArea, dt_snapshot_area, GTK_TYPE_DRAWING_AREA)

void
dt_snapshot_area_class_init (DtSnapshotAreaClass *type)
{
  GTK_WIDGET_CLASS (type)->snapshot
      = gtk::entry<+[] (GtkWidget *widget, GtkSnapshot *snapshot)
                     {
                       if (const auto *draw
                           = gtk::attached<snapshot_draw> (widget))
                         (*draw) (snapshot, gtk_widget_get_width (widget),
                                  gtk_widget_get_height (widget),
                                  gtk_widget_get_scale_factor (widget));
                     }>;
}

void
dt_snapshot_area_init (DtSnapshotArea *)
{
}
}

GtkWidget *
snapshot_area (const char *label, int width, int height, snapshot_draw draw,
               GtkAccessibleRole role)
{
  auto *widget = GTK_WIDGET (g_object_new (
      dt_snapshot_area_get_type (), "accessible-role", role, "content-width",
      width, "content-height", height, nullptr));
  std::unique_ptr<GtkWidget, discard_floating> pending (widget);
  gtk_accessible_update_property (GTK_ACCESSIBLE (widget),
                                  GTK_ACCESSIBLE_PROPERTY_LABEL, label, -1);
  gtk::attach<snapshot_draw> (widget, std::move (draw));
  gtk_widget_set_overflow (widget, GTK_OVERFLOW_HIDDEN);
  return pending.release ();
}

static GdkTexture *
_texture (int width, int height, std::size_t stride, GBytes *bytes,
          GdkMemoryFormat format, GdkColorState *color)
{
  g_autoptr (GdkMemoryTextureBuilder) builder
      = gdk_memory_texture_builder_new ();
  gdk_memory_texture_builder_set_width (builder, width);
  gdk_memory_texture_builder_set_height (builder, height);
  gdk_memory_texture_builder_set_stride (builder, stride);
  gdk_memory_texture_builder_set_bytes (builder, bytes);
  gdk_memory_texture_builder_set_format (builder, format);
  gdk_memory_texture_builder_set_color_state (builder, color);
  return gdk_memory_texture_builder_build (builder);
}

void
snapshot_raster (GtkSnapshot *snapshot, int width, int height, int scale,
                 const std::function<void (cairo_t *)> &draw)
{
  const std::shared_ptr<cairo_surface_t> surface (
      cairo_image_surface_create (CAIRO_FORMAT_ARGB32, width * scale,
                                  height * scale),
      cairo_surface_destroy);
  cairo_surface_set_device_scale (surface.get (), scale, scale);
  {
    const std::unique_ptr<cairo_t, decltype (&cairo_destroy)> cr (
        cairo_create (surface.get ()), cairo_destroy);
    draw (cr.get ());
  }
  cairo_surface_flush (surface.get ());
  if (cairo_surface_status (surface.get ()) != CAIRO_STATUS_SUCCESS)
    throw std::bad_alloc ();
  const auto stride = cairo_image_surface_get_stride (surface.get ());
  g_autoptr (GBytes) bytes
      = gtk::bytes (cairo_image_surface_get_data (surface.get ()),
                    std::size_t (stride) * height * scale, surface);
  g_autoptr (GdkColorState) srgb = gdk_color_state_get_srgb ();
  g_autoptr (GdkTexture) texture = _texture (
      width * scale, height * scale, stride, bytes, GDK_MEMORY_DEFAULT, srgb);
  const auto area = GRAPHENE_RECT_INIT (0, 0, float (width), float (height));
  gtk_snapshot_append_texture (snapshot, texture, &area);
}

render_frame
display_rgb (const image_buffer &rgb, const bound_target &device)
{
  render_frame frame{ rgb,
                      bind_target ({ DT_COLORSPACE_LIN_REC709, "",
                                     DT_INTENT_RELATIVE_COLORIMETRIC, 0,
                                     203 }),
                      display_targets{ device }, DT_COLORSPACE_LIN_REC709 };
  if (device.profile)
    frame.monitor_codes = encode_frame (frame);
  return frame;
}

GdkTexture *
frame_texture (const render_frame &frame)
{
  // LCMS already produced the monitor codes. sRGB preserves them on an
  // unmanaged desktop
  const auto &pixels
      = frame.monitor_codes ? *frame.monitor_codes : frame.pixels;
  if (pixels.format ()
      != sample_format{ color_model::rgb, channel_role::alpha })
    throw std::invalid_argument ("display requires straight RGBA");
  const auto bounds = pixels.bounds ();
  const auto *host = &pixels (bounds.x, bounds.y);
  g_autoptr (GdkColorState) color = nullptr;
  if (frame.monitor_codes)
    color = gdk_color_state_get_srgb ();
  else
    switch (frame.encoding)
      {
      case DT_COLORSPACE_LIN_REC709:
        color = gdk_color_state_get_srgb_linear ();
        break;
      case DT_COLORSPACE_LIN_REC2020:
        color = gdk_color_state_get_rec2100_linear ();
        break;
      default:
        throw std::invalid_argument ("unsupported linear display encoding");
      }

  // a snapshot can outlive both its window and the job. retain exactly
  // the valid span, including row padding but no trailing crop overread.
  const auto stride = pixels.row_stride () * sizeof (float);
  const auto length
      = (bounds.height - 1) * stride + bounds.width * 4 * sizeof (float);
  g_autoptr (GBytes) bytes = gtk::bytes (host, length, pixels);
  return _texture (bounds.width, bounds.height, stride, bytes,
                   GDK_MEMORY_R32G32B32A32_FLOAT, color);
}

namespace
{
static double
_density (GtkWidget *widget)
{
  if (auto *native = gtk_widget_get_native (widget))
    if (auto *surface = gtk_native_get_surface (native))
      return gdk_surface_get_scale (surface);
  return gtk_widget_get_scale_factor (widget);
}

static void
_snapshot (GtkWidget *widget, GtkSnapshot *snapshot)
{
  auto &state = _state (widget);
  if (state.retained)
    {
      gtk_snapshot_append_texture (snapshot, state.retained.get (),
                                   &state.retained_area);
      return;
    }
  const auto map = canvas_mapping (widget);
  if (!map)
    return;
  graphene_rect_t rect;
  graphene_rect_init (&rect, map->origin.x, map->origin.y,
                      map->bounds.width * map->scale,
                      map->bounds.height * map->scale);
  if (state.assessment)
    {
      const auto w = gtk_widget_get_width (widget),
                 h = gtk_widget_get_height (widget);
      const float border = state.border (w, h);
      const GdkRGBA gray{ .4663f, .4663f, .4663f, 1 }, white{ 1, 1, 1, 1 };
      graphene_rect_t area, visible;
      graphene_rect_init (&area, 0, 0, w, h);
      gtk_snapshot_append_color (snapshot, &gray, &area);
      graphene_rect_inset (&area, border, border);
      if (graphene_rect_intersection (&area, &rect, &visible))
        {
          graphene_rect_inset (&visible, -state.options.white * border,
                               -state.options.white * border);
          gtk_snapshot_append_color (snapshot, &white, &visible);
        }
      gtk_snapshot_push_clip (snapshot, &area);
    }
  else if (state.options.margin)
    {
      const auto w = gtk_widget_get_width (widget),
                 h = gtk_widget_get_height (widget);
      const float margin = state.border (w, h);
      graphene_rect_t area;
      graphene_rect_init (&area, margin, margin, w - 2 * margin,
                          h - 2 * margin);
      gtk_snapshot_push_clip (snapshot, &area);
    }
#ifdef DT_WAYLAND
  if (!state.layer
      || !state.layer->draw (snapshot, state.texture.get (), state.presented,
                             rect, map->origin, map->scale))
#endif
    {
      state.prepare_layer ();
      // scale quantized values directly to device pixels, without an
      // intermediate logical-pixel raster on the Cairo renderer
      const auto device = _density (widget);
      if (map->scale * device > 1 && state.original)
        {
          gtk_snapshot_save (snapshot);
          gtk_snapshot_scale (snapshot, 1.f / device, 1.f / device);
          graphene_rect_t physical;
          graphene_rect_init (&physical, rect.origin.x * device,
                              rect.origin.y * device, rect.size.width * device,
                              rect.size.height * device);
          gtk_snapshot_append_scaled_texture (snapshot, state.texture.get (),
                                              GSK_SCALING_FILTER_NEAREST,
                                              &physical);
          gtk_snapshot_restore (snapshot);
        }
      else
        gtk_snapshot_append_texture (snapshot, state.texture.get (), &rect);
    }
  if (state.assessment || state.options.margin)
    gtk_snapshot_pop (snapshot);
  if (state.overlay)
    state.overlay (snapshot, { *map, state.displayed, state.original });
  if (const auto tool = state.tool (); tool->overlay)
    tool->overlay (snapshot, { *map, state.displayed, state.original });
}

static void
_dispose (GObject *object)
{
  if (auto *state = gtk::attached<canvas_state> (object))
    {
      state->refresh = {};
      state->scale_changed = {};
      state->moved = {};
      state->overlay = {};
      if (state->owner)
        state->owner->end ();
    }
}

static void
_clamp_center (GtkWidget *widget)
{
  auto &state = _state (widget);
  const auto map = canvas_mapping (widget);
  if (!map)
    return;
  const double w = gtk_widget_get_width (widget),
               h = gtk_widget_get_height (widget);
  const auto border = state.border (w, h);
  const double pw = map->bounds.width * map->scale,
               ph = map->bounds.height * map->scale;
  const double x = std::max (0., .5 * (1 - (w - 2 * border) / pw)),
               y = std::max (0., .5 * (1 - (h - 2 * border) / ph));
  canvas_limits limits{ x, x, y, y };
  if (const auto tool = state.tool (); tool->extend)
    tool->extend (limits, { *map, state.displayed, state.original });

  double left = state.held_left, right = state.held_right;
  if (auto *panel = state.obstruction.get ();
      panel && gtk_widget_get_mapped (panel))
    {
      const double width = gtk_widget_get_width (panel);
      if (gtk_widget_get_halign (panel) == GTK_ALIGN_START)
        left = std::max (left, width);
      if (gtk_widget_get_halign (panel) == GTK_ALIGN_END)
        right = std::max (right, width);
    }
  state.center.x = std::clamp (state.center.x, -limits.left - left / pw,
                               limits.right + right / pw);
  state.center.y = std::clamp (state.center.y, -limits.top, limits.bottom);
  // after a floating panel closes, keep only the allowance still in use
  state.held_left = std::max (0., (-state.center.x - limits.left) * pw);
  state.held_right = std::max (0., (state.center.x - limits.right) * pw);
  state.prepare_layer ();
}

static void
_scale_changed (GtkWidget *widget)
{
  _clamp_center (widget);
  if (const auto &moved = _state (widget).moved)
    moved ();
  if (const auto &notify = _state (widget).scale_changed)
    if (const auto map = canvas_mapping (widget))
      notify (map->scale * map->grid.scale * _density (widget));
}

static void
_allocate (GtkWidget *widget, int, int, int)
{
  _scale_changed (widget);
}

static void
dt_canvas_class_init (DtCanvasClass *type)
{
  type->snapshot = gtk::entry<_snapshot>;
  type->size_allocate = gtk::entry<_allocate>;
  gtk_widget_class_set_css_name (type, "image-canvas");
  gtk_widget_class_set_accessible_role (type, GTK_ACCESSIBLE_ROLE_IMG);
  G_OBJECT_CLASS (type)->dispose = [] (GObject *object) noexcept
    {
      gtk::entry<_dispose> (object);
      G_OBJECT_CLASS (dt_canvas_parent_class)->dispose (object);
    };
}

static void
dt_canvas_init (DtCanvas *)
{
}
}

GtkWidget *
image_canvas (const char *label, std::shared_ptr<render_view> view,
              std::shared_ptr<const decoded_image> original,
              std::function<void ()> refresh)
{
  auto *widget = GTK_WIDGET (g_object_new (dt_canvas_get_type (), nullptr));
  std::unique_ptr<GtkWidget, discard_floating> pending (widget);
  gtk::attach<canvas_state> (widget);
  gtk_widget_set_overflow (widget, GTK_OVERFLOW_HIDDEN);
  gtk_widget_set_focusable (widget, true);
  gtk_widget_set_hexpand (widget, true);
  gtk_widget_set_vexpand (widget, true);
  gtk::on (widget, "map",
           [] (GtkWidget *self)
             {
               auto &state = _state (self);
               state.view->show ();
               auto *surface
                   = gtk_native_get_surface (gtk_widget_get_native (self));
               state.density = gtk::connect (surface, "notify::scale",
                                             [self]
                                               {
                                                 _scale_changed (self);
                                                 gtk_widget_queue_draw (self);
                                               });
#ifdef DT_WAYLAND
               if (wayland_layer::supported (gtk_widget_get_display (self)))
                 {
                   state.layer = std::make_unique<wayland_layer> (self);
                   state.prepare.emplace (
                       [self]
                         {
                           auto &s = _state (self);
                           if (const auto map = canvas_mapping (self))
                             s.layer->prepare (s.presented, map->origin,
                                               map->scale);
                         });
                 }
#endif
             });
  gtk::on (widget, "unmap",
           [] (GtkWidget *self)
             {
               auto &state = _state (self);
               state.density = {};
               state.hide ();
#ifdef DT_WAYLAND
               state.prepare.reset ();
               state.layer.reset ();
#endif
             });
  gtk_accessible_update_property (GTK_ACCESSIBLE (widget),
                                  GTK_ACCESSIBLE_PROPERTY_LABEL, label, -1);
  bind_canvas (widget, std::move (view), std::move (original),
               std::move (refresh));
  return pending.release ();
}

static double
_factor (GtkWidget *canvas, pixel_rect bounds, sample_grid grid)
{
  const auto &state = _state (canvas);
  const double w = gtk_widget_get_width (canvas),
               h = gtk_widget_get_height (canvas);
  const auto border = state.border (w, h);
  const double sx = (w - 2 * border) / bounds.width,
               sy = (h - 2 * border) / bounds.height;
  double factor = std::min (sx, sy);
  switch (state.zoom.mode)
    {
    case zoom_mode::fit:
      break;
    case zoom_mode::small:
      factor *= .5;
      break;
    case zoom_mode::fill:
      factor = std::max (sx, sy);
      break;
    case zoom_mode::fixed:
      factor = state.zoom.scale / (grid.scale * _density (canvas));
      break;
    }
  return factor;
}

sample_grid
canvas_grid (GtkWidget *canvas, pixel_rect native)
{
  if (!gtk_widget_get_width (canvas) || !gtk_widget_get_height (canvas))
    return {};
  const auto device = _factor (canvas, native, {}) * _density (canvas);
  return { std::min (1., device) };
}

std::optional<canvas_transform>
canvas_mapping (GtkWidget *canvas)
{
  const auto &state = _state (canvas);
  const double w = gtk_widget_get_width (canvas),
               h = gtk_widget_get_height (canvas);
  if (!state.displayed || !w || !h)
    return {};
  const auto &pixels = state.displayed->frame->pixels;
  const auto bounds = pixels.bounds ();
  double factor = _factor (canvas, bounds, pixels.grid ());
  const auto device = _density (canvas);
  const bool exact = std::abs (factor * device - 1) < 1e-8;
  if (exact)
    factor = 1. / device;
  pixel_point origin{ w * .5 - (.5 + state.center.x) * factor * bounds.width,
                      h * .5
                          - (.5 + state.center.y) * factor * bounds.height };
  if (exact)
    origin = { std::round (origin.x * device) / device,
               std::round (origin.y * device) / device };
  return canvas_transform{ bounds, pixels.grid (), origin, factor };
}

void
on_canvas_scale (GtkWidget *canvas, std::function<void (double)> observe)
{
  _state (canvas).scale_changed = std::move (observe);
  _scale_changed (canvas);
}

void
canvas_obstruction (GtkWidget *canvas, GtkWidget *panel)
{
  _state (canvas).obstruction = panel;
}

static void
_set_center (GtkWidget *canvas, pixel_point center)
{
  auto &state = _state (canvas);
  state.center = center;
  _clamp_center (canvas);
  if (state.moved)
    state.moved ();
  gtk_widget_queue_draw (canvas);
}

void
pan_canvas (GtkWidget *canvas, double dx, double dy)
{
  if (const auto map = canvas_mapping (canvas))
    {
      const auto center = _state (canvas).center;
      _set_center (canvas,
                   { center.x - dx / (map->bounds.width * map->scale),
                     center.y - dy / (map->bounds.height * map->scale) });
    }
}

void
canvas_overlay (GtkWidget *canvas,
                std::function<void (GtkSnapshot *, const canvas_frame &)> draw)
{
  _state (canvas).overlay = std::move (draw);
  gtk_widget_queue_draw (canvas);
}

void
set_display_texture (GtkWidget *canvas,
                     std::shared_ptr<const render_frame> frame)
{
  auto &state = _state (canvas);
  if (state.presented == frame)
    return;
  state.texture.reset (frame_texture (*frame));
  state.presented = std::move (frame);
  state.prepare_layer ();
  gtk_widget_queue_draw (canvas);
}

void
on_canvas_move (GtkWidget *canvas, std::function<void ()> callback)
{
  _state (canvas).moved = std::move (callback);
}

void
configure_canvas (GtkWidget *canvas, canvas_options options)
{
  _state (canvas).options = options;
  _scale_changed (canvas);
  gtk_widget_queue_draw (canvas);
}

void
set_assessment (GtkWidget *canvas, bool enabled)
{
  _state (canvas).assessment = enabled;
  _scale_changed (canvas);
  gtk_widget_queue_draw (canvas);
}

void
bypass_canvas (GtkWidget *canvas, bool bypass)
{
  auto &state = _state (canvas);
  state.bypass = bypass;
  state.show_hint ();
}

bool
canvas_bypassed (GtkWidget *canvas)
{
  return _state (canvas).bypass;
}

bool
canvas_free (GtkWidget *canvas)
{
  return !_state (canvas).owner;
}

canvas_zoom
canvas_magnification (GtkWidget *canvas)
{
  auto zoom = _state (canvas).zoom;
  if (const auto map = canvas_mapping (canvas))
    zoom.scale = map->scale * map->grid.scale * _density (canvas);
  return zoom;
}

void
set_magnification (GtkWidget *canvas, canvas_zoom zoom,
                   std::optional<pixel_point> anchor)
{
  auto &state = _state (canvas);
  const auto before = canvas_mapping (canvas);
  state.zoom = zoom;
  if (zoom.mode == zoom_mode::fit || zoom.mode == zoom_mode::small)
    {
      state.center = {};
      state.held_left = state.held_right = 0;
    }
  else if (before)
    {
      const auto fixed = anchor.value_or (
          pixel_point{ gtk_widget_get_width (canvas) * .5,
                       gtk_widget_get_height (canvas) * .5 });
      const auto after = canvas_mapping (canvas);
      const auto moved = after->forward (before->reverse (fixed));
      state.center.x
          += (moved.x - fixed.x) / (after->bounds.width * after->scale);
      state.center.y
          += (moved.y - fixed.y) / (after->bounds.height * after->scale);
    }
  _scale_changed (canvas);
  gtk_widget_queue_draw (canvas);
}

void
fit_canvas (GtkWidget *canvas)
{
  set_magnification (canvas, {});
}

void
zoom_canvas (GtkWidget *canvas, pixel_point anchor, double factor)
{
  const auto z = canvas_magnification (canvas);
  set_magnification (
      canvas,
      { zoom_mode::fixed, std::clamp (z.scale * factor, 1e-6, 65536.) },
      anchor);
}

namespace
{
struct viewport
{
  double width, height, fit;
  explicit viewport (GtkWidget *canvas)
  {
    const double w = gtk_widget_get_width (canvas),
                 h = gtk_widget_get_height (canvas);
    const auto border = _state (canvas).border (w, h);
    width = w - 2 * border;
    height = h - 2 * border;
    const auto &image = _state (canvas).displayed->frame->pixels;
    fit = std::min (width / image.bounds ().width,
                    height / image.bounds ().height)
          * image.grid ().scale * _density (canvas);
  }
  double
  constrain (double old, double value, bool locked) const
  {
    const double floor = std::min (.5 * fit, 1.);
    if (!locked)
      return std::clamp (value, floor, 16.);
    const double low = fit <= 2 && old >= fit ? fit : floor;
    const double high = old > 2                ? 16.
                        : fit > 2              ? fit
                        : (old > 1 || fit > 1) ? 2.
                                               : 1.;
    return std::clamp (value, low, high);
  }
};
}

void
scroll_canvas (GtkWidget *canvas, bool up, bool constrained,
               std::optional<pixel_point> anchor)
{
  if (!canvas_mapping (canvas))
    return;
  const viewport frame (canvas);
  const double old = canvas_magnification (canvas).scale;
  const double step = (up ? old >= 2 : old > 2) ? 2. : 1.1;
  auto value = up ? old * step : old / step;
  for (double stop : { frame.fit <= 2 ? frame.fit : 0., 1., 2. })
    if ((value - stop) * (old - stop) < 0)
      {
        value = stop;
        break;
      }
  value = frame.constrain (old, value, constrained);
  set_magnification (
      canvas,
      { value == frame.fit ? zoom_mode::fit : zoom_mode::fixed, value },
      anchor);
}

void
pinch_canvas (GtkWidget *canvas, pixel_point anchor, double factor,
              bool constrained)
{
  if (!canvas_mapping (canvas))
    return;
  const auto old = canvas_magnification (canvas).scale;
  set_magnification (canvas,
                     { zoom_mode::fixed, viewport (canvas).constrain (
                                             old, old * factor, constrained) },
                     anchor);
}

void
move_canvas (GtkWidget *canvas, double horizontal, double vertical)
{
  if (!canvas_mapping (canvas))
    return;
  const viewport frame (canvas);
  pan_canvas (canvas, -horizontal * frame.width, -vertical * frame.height);
}

void
position_canvas (GtkWidget *canvas, pixel_point fraction)
{
  if (canvas_mapping (canvas))
    _set_center (canvas, { fraction.x - .5, fraction.y - .5 });
}

void
canvas_claim::detach (bool notify) noexcept
{
  auto *widget = std::exchange (canvas, nullptr);
  if (!widget)
    return;
  const auto last = tool;
  auto &state = _state (widget);
  const auto held = std::exchange (state.held, {});
  if (state.owner == this)
    {
      state.owner = nullptr;
      canvas_hint (widget, "");
      if (last->extend)
        _clamp_center (widget);
      gtk_widget_set_cursor (widget, nullptr);
      gtk_widget_queue_draw (widget);
    }
  const bool viewed = bool (last->view);
  const auto alive = gtk::hold (widget);
  // a destructor can get here, and one failure must not skip the others
  if (held)
    gtk::guard ("cancel",
                [&]
                  {
                    _tool_drag (*last, held->point) (drag_phase::cancel,
                                                     held->point, held->frame);
                  });
  if (notify && last->ended)
    gtk::guard ("ended", [&] { last->ended (); });
  if (viewed)
    gtk::guard ("refresh", [&] { _refresh (widget); });
}

void
canvas_claim::redraw () const
{
  if (canvas)
    gtk_widget_queue_draw (canvas);
}
void
canvas_claim::render () const
{
  if (canvas)
    _refresh (canvas);
}
void
canvas_claim::set_cursor (const char *name) const
{
  if (canvas)
    gtk_widget_set_cursor_from_name (canvas, name);
}

void
bind_canvas_hints (GtkWidget *canvas, GtkLabel *label, std::string fallback)
{
  auto &state = _state (canvas);
  if (state.hinter.get () == label && state.fallback == fallback)
    return;
  state.hinter = label;
  state.fallback = std::move (fallback);
  state.show_hint ();
}

void
canvas_hint (GtkWidget *canvas, const char *markup)
{
  auto &state = _state (canvas);
  if (state.hint != markup)
    {
      state.hint = markup;
      state.show_hint ();
    }
}

void
canvas_claim::hint (const char *markup) const
{
  if (canvas)
    canvas_hint (canvas, markup);
}

std::optional<std::array<mask_point, 4>>
canvas_claim::corners (instance_id id, double inset) const
{
  if (!canvas)
    return {};
  const auto frame = _frame (canvas);
  if (!frame || !_state (canvas).view->current (frame->image->id))
    return {};
  const auto view = frame->project (id);
  if (!view)
    return {};
  const auto &map = frame->map;
  const int w = gtk_widget_get_width (canvas),
            h = gtk_widget_get_height (canvas);
  const double border = _state (canvas).border (w, h);
  const auto low = map.reverse ({ border, border }),
             high = map.reverse ({ w - border, h - border });
  const auto edges = [inset] (double start, double end, int origin, int size)
    {
      const auto left = std::max (start, origin - .5);
      const auto right = std::min (end, origin + size - .5);
      const auto margin = std::min (inset, (right - left) / 4);
      return std::pair{ left + margin, right - margin };
    };
  const auto [l, r] = edges (low.x, high.x, map.bounds.x, map.bounds.width);
  const auto [t, b] = edges (low.y, high.y, map.bounds.y, map.bounds.height);
  return std::array{ view->normalize ({ l, t }), view->normalize ({ r, t }),
                     view->normalize ({ r, b }), view->normalize ({ l, b }) };
}

std::shared_ptr<canvas_claim>
claim_canvas (GtkWidget *canvas, canvas_tool tool)
{
  std::shared_ptr<canvas_claim> claim (
      new canvas_claim (canvas, std::move (tool)));
  const bool viewed = bool (claim->tool->view);
  canvas_hint (canvas, "");
  // replace first. the previous tool can claim again from its own end
  if (auto *previous = std::exchange (_state (canvas).owner, claim.get ()))
    {
      gtk_widget_set_cursor (canvas, nullptr);
      previous->end ();
    }
  claim->redraw ();
  if (viewed)
    claim->render ();
  return claim;
}

void
adjust_view (GtkWidget *canvas, render_options &options)
{
  if (const auto tool = _state (canvas).tool (); tool->view)
    tool->view (options);
}

bool
canvas_key (GtkWidget *canvas, guint key, GdkModifierType modifiers)
{
  auto &state = _state (canvas);
  const bool accept = key == GDK_KEY_Return || key == GDK_KEY_KP_Enter
                      || key == GDK_KEY_ISO_Enter;
  if (!state.owner || state.held || modifiers
      || (!accept && key != GDK_KEY_Escape))
    return false;
  auto *owner = state.owner;
  const auto tool = state.tool ();
  if (tool->key && tool->key (accept ? tool_key::accept : tool_key::cancel))
    return true;
  if (accept)
    return false;
  if (state.owner == owner)
    owner->end ();
  return true;
}

bool
present_canvas (GtkWidget *canvas)
{
  auto &state = _state (canvas);
  auto current = state.view->accepted ();
  if (!current || current == state.displayed
      || !state.view->current (current->id))
    return false;
  set_display_texture (canvas, current->frame);
  state.retained.reset ();
  state.displayed = std::move (current);
  _scale_changed (canvas);
  gtk_widget_queue_draw (canvas);
  return true;
}

static void
_drag (GtkWidget *canvas, drag_phase phase, pointer_sample point)
{
  auto &s = _state (canvas);
  const auto tool = s.tool ();
  if (phase == drag_phase::begin)
    {
      const auto frame = _frame (canvas);
      const auto &drag = _tool_drag (*tool, point);
      const bool primary = point.button == GDK_BUTTON_PRIMARY;
      if (primary || drag)
        gtk_widget_grab_focus (canvas);
      if (!s.bypass && frame && drag && drag (phase, point, *frame))
        {
          if (s.tool () == tool)
            s.held.emplace (point, *frame);
          else
            drag (drag_phase::cancel, point, *frame);
          return;
        }
      if (!primary)
        return;
      s.panning = true;
      s.start = { point.x, point.y };
      s.initial = s.center;
      return;
    }
  const bool last = phase != drag_phase::update;
  if (s.held)
    {
      if (auto frame = _frame (canvas))
        s.held->frame = std::move (*frame);
      s.held->point = point;
      const auto held = *s.held;
      if (last)
        s.held.reset ();
      _tool_drag (*tool, held.point) (phase, point, held.frame);
      return;
    }
  // the tool that took this drag has ended
  if (!s.panning)
    return;
  if (last)
    s.panning = false;
  if (phase == drag_phase::cancel)
    _set_center (canvas, s.initial);
  else
    {
      const auto from
          = std::exchange (s.start, pixel_point{ point.x, point.y });
      pan_canvas (canvas, point.x - from.x, point.y - from.y);
    }
}

static void
_hover (GtkWidget *canvas, std::optional<pointer_sample> point)
{
  const auto tool = _state (canvas).tool ();
  if (!point)
    canvas_hint (canvas, "");
  if (const auto frame = _frame (canvas); frame && tool->hover)
    tool->hover (point, *frame);
}

void
unbind_canvas (GtkWidget *canvas, bool retain)
{
  auto &state = _state (canvas);
  state.refresh = {};
  state.scale_changed = {};
  state.moved = {};
  state.overlay = {};
  if (state.owner)
    state.owner->end ();
  canvas_hint (canvas, "");
  unbind_input (canvas);
  if (!retain)
    state.retained.reset ();
  else if (const auto map = canvas_mapping (canvas))
    {
      state.retained = std::move (state.texture);
      graphene_rect_init (&state.retained_area, map->origin.x, map->origin.y,
                          map->bounds.width * map->scale,
                          map->bounds.height * map->scale);
    }
  state.hide ();
  state.original.reset ();
  gtk_widget_queue_draw (canvas);
}

void
bind_canvas (GtkWidget *canvas, std::shared_ptr<render_view> view,
             std::shared_ptr<const decoded_image> original,
             std::function<void ()> refresh)
{
  auto &state = _state (canvas);
  if (state.view && !state.retained)
    unbind_canvas (canvas);
  state.original = std::move (original);
  state.refresh = std::move (refresh);
  state.view = std::move (view);
  state.view->show ();
  fit_canvas (canvas);
  bind_input (
      canvas,
      { .drag = [canvas] (drag_phase phase, pointer_sample point)
          { _drag (canvas, phase, point); },
        .motion = [canvas] (pointer_sample point) { _hover (canvas, point); },
        .leave = [canvas] { _hover (canvas, {}); },
        .secondary =
            [canvas] (pointer_sample p)
          {
            const auto tool = _state (canvas).tool ();
            if (const auto frame = _frame (canvas);
                frame && tool->secondary && !_state (canvas).held)
              tool->secondary (p, *frame);
          },
        .scroll =
            [canvas] (pointer_sample point, double dx, double dy)
          {
            const auto tool = _state (canvas).tool ();
            if (const auto frame = _frame (canvas);
                !_state (canvas).bypass && frame && tool->scroll
                && tool->scroll (point, dx, dy, *frame))
              return true;
            if (_state (canvas).held)
              return true;
            const bool constrained = !(point.modifiers & GDK_CONTROL_MASK);
            if (point.unit == GDK_SCROLL_UNIT_WHEEL)
              scroll_canvas (canvas, dy < 0, constrained,
                             pixel_point{ point.x, point.y });
            else
              pinch_canvas (canvas, { point.x, point.y },
                            std::exp2 (-dy * .01), constrained);
            return true;
          },
        .double_click = [canvas] (pointer_sample)
          { _state (canvas).tool ()->double_click (); },
        .middle =
            [canvas] (pointer_sample p)
          {
            const auto z = canvas_magnification (canvas);
            const bool cycle = _state (canvas).options.cycle
                               || (p.modifiers & GDK_CONTROL_MASK);
            if (z.scale >= 2 || (z.scale >= 1 && !cycle))
              fit_canvas (canvas);
            else
              set_magnification (canvas,
                                 { zoom_mode::fixed, z.scale >= 1 ? 2. : 1. },
                                 pixel_point{ p.x, p.y });
          },
        .drag_secondary
        = [canvas] { return bool (_state (canvas).tool ()->secondary_drag); },
        .pinch =
            [canvas] (pointer_sample p, double factor)
          {
            pinch_canvas (canvas, { p.x, p.y }, factor,
                          !(p.modifiers & GDK_CONTROL_MASK));
          },
        .double_click_enabled =
            [canvas]
          {
            const auto &s = _state (canvas);
            return !s.bypass && s.tool ()->double_click && _frame (canvas);
          },
        .finish_pen_stroke =
            [canvas]
          {
            const auto &s = _state (canvas);
            const auto tool = s.tool ();
            return s.held && tool->finish_pen_stroke
                   && tool->finish_pen_stroke ();
          } });
}
}
