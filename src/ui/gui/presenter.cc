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
  const auto &root = *image->request->closure.root;
  if (!original
      || std::ranges::find (root.stack, id, &instance::id)
             == root.stack.end ())
    return {};
  return edit_projection (root, id, photo_frame (*original),
                          image->request->options);
}

struct canvas_state
{
  std::shared_ptr<render_view> view;
  std::shared_ptr<const view_frame> displayed;
  gtk::owned<GdkTexture> texture{}, retained{};
  graphene_rect_t retained_area{};
  std::shared_ptr<const decoded_image> original{};
  std::function<void ()> refresh;
  std::function<void (double)> scale_changed{};
  canvas_claim *owner = nullptr;
  struct grab
  {
    pointer_sample point;
    canvas_frame frame;
  };
  std::optional<grab> held; // the drag the owner took
  std::unique_ptr<wayland_layer>
      layer; // while mapped, where the compositor converts
  bool assessment = false;
  double
  border (double width, double height) const
  {
    return assessment ? std::floor (.2 * std::min (width, height)) : 0;
  }

  bool panning = false;
  double zoom = 1;
  pixel_point pan{}, initial{}, start{};

  ~canvas_state () { hide (); }

  std::shared_ptr<const canvas_tool>
  tool () const
  {
    static const auto none = std::make_shared<const canvas_tool> ();
    return owner ? owner->tool : none;
  }

  void
  hide ()
  {
    if (view)
      view->hide ();
    if (layer)
      layer->hide ();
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

std::shared_ptr<cairo_surface_t>
texture_surface (GdkTexture *texture)
{
  const int w = gdk_texture_get_width (texture),
            h = gdk_texture_get_height (texture);
  std::shared_ptr<cairo_surface_t> result (
      cairo_image_surface_create (CAIRO_FORMAT_ARGB32, w, h),
      cairo_surface_destroy);
  if (cairo_surface_status (result.get ()) != CAIRO_STATUS_SUCCESS)
    throw std::bad_alloc ();
  auto *download = gdk_texture_downloader_new (texture);
  gdk_texture_downloader_set_format (download, GDK_MEMORY_DEFAULT);
  auto *srgb = gdk_color_state_get_srgb ();
  gdk_texture_downloader_set_color_state (download, srgb);
  gdk_color_state_unref (srgb);
  gdk_texture_downloader_download_into (
      download, cairo_image_surface_get_data (result.get ()),
      cairo_image_surface_get_stride (result.get ()));
  gdk_texture_downloader_free (download);
  cairo_surface_mark_dirty (result.get ());
  return result;
}

GdkTexture *
frame_texture (const render_frame &frame)
{
  // GDK's surfaces are untagged: they pass sRGB codes to the monitor, or
  // to the compositor, unchanged. codes for a monitor profile go the same way
  const auto &pixels
      = frame.monitor_codes ? *frame.monitor_codes : frame.pixels;
  if (pixels.format ()
      != sample_format{ color_model::rgb, channel_role::alpha })
    throw std::invalid_argument ("display requires straight RGBA");
  const auto bounds = pixels.bounds ();
  const auto *host = &pixels (bounds.x, bounds.y);
  GdkColorState *color;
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
  auto *bytes = gtk::bytes (host, length, pixels);
  auto *builder = gdk_memory_texture_builder_new ();
  gdk_memory_texture_builder_set_width (builder, bounds.width);
  gdk_memory_texture_builder_set_height (builder, bounds.height);
  gdk_memory_texture_builder_set_stride (builder, stride);
  gdk_memory_texture_builder_set_bytes (builder, bytes);
  gdk_memory_texture_builder_set_format (builder,
                                         GDK_MEMORY_R32G32B32A32_FLOAT);
  gdk_memory_texture_builder_set_color_state (builder, color);
  gdk_color_state_unref (color);
  auto *texture = gdk_memory_texture_builder_build (builder);
  g_bytes_unref (bytes);
  g_object_unref (builder);
  return texture;
}

namespace
{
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
          graphene_rect_inset (&visible, -.4f * border, -.4f * border);
          gtk_snapshot_append_color (snapshot, &white, &visible);
        }
      gtk_snapshot_push_clip (snapshot, &area);
    }
  if (!state.layer
      || !state.layer->draw (snapshot, state.texture.get (),
                             *state.displayed->frame, rect))
    gtk_snapshot_append_texture (snapshot, state.texture.get (), &rect);
  if (state.assessment)
    gtk_snapshot_pop (snapshot);
  if (const auto tool = state.tool (); tool->overlay)
    tool->overlay (snapshot, { *map, state.displayed, state.original });
}

static void
_dispose (GObject *object)
{
  auto &state = _state (GTK_WIDGET (object));
  state.refresh = {};
  state.scale_changed = {};
  if (state.owner)
    state.owner->end ();
}

static void
_scale_changed (GtkWidget *widget)
{
  if (const auto &notify = _state (widget).scale_changed)
    if (const auto map = canvas_mapping (widget))
      notify (map->scale * map->grid.scale
              * gtk_widget_get_scale_factor (widget));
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
dt_canvas_init (DtCanvas *canvas)
{
  auto *widget = GTK_WIDGET (canvas);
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
               if (color_managed (gtk_widget_get_display (self)))
                 state.layer = std::make_unique<wayland_layer> (self);
             });
  gtk::on (widget, "unmap",
           [] (GtkWidget *self)
             {
               auto &state = _state (self);
               state.hide ();
               state.layer.reset ();
             });
}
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
  const auto border = state.border (w, h);
  const double factor = state.zoom
                        * std::min ((w - 2 * border) / bounds.width,
                                    (h - 2 * border) / bounds.height);
  const pixel_point origin{ (w - factor * bounds.width) * .5 + state.pan.x,
                            (h - factor * bounds.height) * .5 + state.pan.y };
  return canvas_transform{ bounds, pixels.grid (), origin, factor };
}

void
on_canvas_scale (GtkWidget *canvas, std::function<void (double)> observe)
{
  _state (canvas).scale_changed = std::move (observe);
  _scale_changed (canvas);
}

void
pan_canvas (GtkWidget *canvas, double dx, double dy)
{
  auto &state = _state (canvas);
  state.pan.x += dx;
  state.pan.y += dy;
  gtk_widget_queue_draw (canvas);
}

void
zoom_canvas (GtkWidget *canvas, pixel_point anchor, double factor)
{
  const auto before = canvas_mapping (canvas);
  if (!before)
    return;
  auto &state = _state (canvas);
  state.zoom = std::clamp (state.zoom * factor, .125, 256.);
  const auto after = canvas_mapping (canvas);
  if (!after)
    return;
  const auto moved = after->forward (before->reverse (anchor));
  pan_canvas (canvas, anchor.x - moved.x, anchor.y - moved.y);
  _scale_changed (canvas);
}

void
set_assessment (GtkWidget *canvas, bool enabled)
{
  _state (canvas).assessment = enabled;
  gtk_widget_queue_draw (canvas);
}

void
fit_canvas (GtkWidget *canvas)
{
  auto &state = _state (canvas);
  state.pan = {};
  state.zoom = 1;
  _scale_changed (canvas);
  gtk_widget_queue_draw (canvas);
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
    gtk::guard ("ended", last->ended);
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

std::shared_ptr<canvas_claim>
claim_canvas (GtkWidget *canvas, canvas_tool tool)
{
  std::shared_ptr<canvas_claim> claim (
      new canvas_claim (canvas, std::move (tool)));
  const bool viewed = bool (claim->tool->view);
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
  state.texture.reset (frame_texture (*current->frame));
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
      if (frame && drag && drag (phase, point, *frame))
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
      s.initial = s.pan;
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
  s.pan = s.initial;
  if (phase != drag_phase::cancel)
    pan_canvas (canvas, point.x - s.start.x, point.y - s.start.y);
  else
    gtk_widget_queue_draw (canvas);
}

static void
_hover (GtkWidget *canvas, std::optional<pointer_sample> point)
{
  const auto tool = _state (canvas).tool ();
  if (const auto frame = _frame (canvas); frame && tool->hover)
    tool->hover (point, *frame);
}

void
unbind_canvas (GtkWidget *canvas, bool retain)
{
  auto &state = _state (canvas);
  state.refresh = {};
  state.scale_changed = {};
  if (state.owner)
    state.owner->end ();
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
                frame && tool->scroll && tool->scroll (point, dx, dy, *frame))
              return true;
            if (_state (canvas).held)
              return true;
            const double step
                = point.unit == GDK_SCROLL_UNIT_WHEEL ? .25 : .01;
            zoom_canvas (canvas, { point.x, point.y }, std::exp2 (-dy * step));
            return true;
          },
        .drag_secondary = [canvas]
          { return bool (_state (canvas).tool ()->secondary_drag); } });
}

GtkWidget *
image_canvas (const char *label, std::shared_ptr<render_view> view,
              std::shared_ptr<const decoded_image> original,
              std::function<void ()> refresh)
{
  auto *canvas = GTK_WIDGET (g_object_new (dt_canvas_get_type (), nullptr));
  gtk_accessible_update_property (GTK_ACCESSIBLE (canvas),
                                  GTK_ACCESSIBLE_PROPERTY_LABEL, label, -1);
  bind_canvas (canvas, std::move (view), std::move (original),
               std::move (refresh));
  return canvas;
}
}
