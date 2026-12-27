/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/graduatednd/settings.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/guides.hpp"
#include "ui/panels/operation_gui.hpp"

#include <glib/gi18n.h>

namespace dt::ops
{
namespace
{
using endpoints = std::array<pixel_point, 2>;

enum class handle
{
  none,
  first,
  last,
  line
};

std::optional<endpoints>
_line (const graduatednd_settings &p)
{
  const auto [nx, ny] = p.normal ();
  const pixel_point center{ .5 + nx * p.level (), .5 + ny * p.level () };
  const pixel_point direction{ ny, -nx };
  double first = -INFINITY, last = INFINITY;
  const auto clip = [&] (double base, double step)
    {
      if (std::abs (step) < 1e-12)
        return base >= 0 && base <= 1;
      const auto [lo, hi] = std::ranges::minmax (
          std::array{ -base / step, (1 - base) / step });
      first = std::max (first, lo);
      last = std::min (last, hi);
      return first < last;
    };
  if (!clip (center.x, direction.x) || !clip (center.y, direction.y))
    return {};
  const auto at = [&] (double t)
    {
      return pixel_point{ center.x + direction.x * t,
                          center.y + direction.y * t };
    };
  return endpoints{ at (std::lerp (first, last, .1)),
                    at (std::lerp (first, last, .9)) };
}

pixel_point
_screen (pixel_point p, const edit_projection &view, const canvas_frame &f)
{
  return f.map.forward (view.forward (
      point_in<space::input>{ view.bounds.x + p.x * view.bounds.width,
                              view.bounds.y + p.y * view.bounds.height }));
}

pixel_point
_normalized (pointer_sample p, const edit_projection &view,
             const canvas_frame &f)
{
  const auto q = view.reverse (f.map.reverse ({ p.x, p.y }));
  return { (q.x - view.bounds.x) / view.bounds.width,
           (q.y - view.bounds.y) / view.bounds.height };
}

handle
_hit (const endpoints &line, pointer_sample p, double reach)
{
  const auto [a, b] = line;
  const double dx = b.x - a.x, dy = b.y - a.y;
  const double x = p.x - a.x, y = p.y - a.y;
  if (std::hypot (x, y) < reach)
    return handle::first;
  if (std::hypot (p.x - b.x, p.y - b.y) < reach)
    return handle::last;
  const double along = x * dx + y * dy, length = std::hypot (dx, dy);
  return along > 0 && along < length * length
                 && std::abs (x * dy - y * dx) < reach * length / 2
             ? handle::line
             : handle::none;
}

struct controls : std::enable_shared_from_this<controls>
{
  panel_context context;
  instance_id id;
  GtkWidget *button;
  std::shared_ptr<canvas_claim> claim{};
  handle hovered = handle::none;
  struct change
  {
    gesture token;
    handle which;
    graduatednd_settings initial;
    endpoints start, preview;
    pixel_point pointer;
  };
  std::optional<change> active{};
  struct placement
  {
    float rotation, offset;
    endpoints line;
  };
  std::optional<placement> placed{};
  bool attached = true;

  controls (const panel_context &c, instance_id id, GtkWidget *b)
      : context (c), id (id), button (b)
  {
  }

  void
  send (const graduatednd_settings &p, std::optional<gesture> token = {})
  {
    context.actions.send (context.editor.id (),
                          replace_settings{ id, operation_values (p), token });
  }

  void
  finish (bool cancel)
  {
    if (const auto end = std::exchange (active, {}))
      context.actions.send (context.editor.id (),
                            end_drag{ end->token, cancel });
  }

  std::optional<endpoints>
  line (const graduatednd_settings &p) const
  {
    if (placed && placed->rotation == p.rotation && placed->offset == p.offset)
      return placed->line;
    return _line (p);
  }

  static endpoints
  screen (const endpoints &line, const edit_projection &view,
          const canvas_frame &f)
  {
    return { _screen (line[0], view, f), _screen (line[1], view, f) };
  }

  static double
  extent (const canvas_frame &f)
  {
    return .01 * f.map.bounds.width * f.map.scale;
  }

  void
  hover (std::optional<pointer_sample> at, const canvas_frame &f)
  {
    hovered = handle::none;
    if (const auto current = context.find<graduatednd_settings> (id);
        at && current)
      if (const auto view = f.project (id))
        if (const auto points = line (*current))
          hovered = _hit (screen (*points, *view, f), *at, 2 * extent (f));
    claim->set_cursor (hovered == handle::line   ? "move"
                       : hovered == handle::none ? nullptr
                                                 : "crosshair");
    claim->redraw ();
  }

  bool
  drag (drag_phase phase, pointer_sample at, const canvas_frame &f)
  {
    const auto current = context.find<graduatednd_settings> (id);
    const auto view = f.project (id);
    if (phase == drag_phase::cancel || !current || !view)
      {
        finish (true);
        if (claim)
          claim->redraw ();
        return false;
      }
    const auto point = _normalized (at, *view, f);
    const bool drawing = at.button == GDK_BUTTON_SECONDARY;
    if (phase == drag_phase::begin)
      {
        const auto points = drawing ? std::optional (endpoints{ point, point })
                                    : line (*current);
        if (!points)
          return false;
        const auto which
            = drawing ? handle::last
                      : _hit (screen (*points, *view, f), at, 2 * extent (f));
        if (which == handle::none)
          return false;
        const auto token = context.actions.begin (context.editor.id (), id);
        if (!token)
          return false;
        active.emplace (*token, which, *current, *points, *points, point);
      }
    else if (active)
      {
        auto &[token, which, initial, start, preview, from] = *active;
        preview = start;
        if (which == handle::line)
          for (auto &p : preview)
            {
              p.x += point.x - from.x;
              p.y += point.y - from.y;
            }
        else
          preview[which == handle::first ? 0 : 1] = point;
        if (phase == drag_phase::end)
          {
            auto p = initial;
            const auto [a, b] = preview;
            if (drawing || (a != b && point != from))
              {
                if (which != handle::line)
                  {
                    // a secondary click places an upward vertical graduation
                    p.rotation = a == b ? -90
                                        : std::atan2 (b.y - a.y, b.x - a.x)
                                              * (180 / std::numbers::pi);
                  }
                const auto n = p.normal ();
                p.offset = 100 * (.5 + n.x * (a.x - .5) + n.y * (a.y - .5));
                placed.reset ();
                if (which != handle::line && a != b)
                  placed.emplace (p.rotation, p.offset, preview);
                send (p, token);
              }
            finish (false);
          }
      }
    if (claim)
      claim->redraw ();
    return true;
  }

  bool
  scroll (pointer_sample at, double, double dy, const canvas_frame &)
  {
    const auto current = context.find<graduatednd_settings> (id);
    if (!current || dy == 0)
      return false;
    if (active)
      return true;
    auto p = *current;
    const float step = dy < 0 ? 1 : -1;
    if (at.modifiers == GDK_CONTROL_MASK)
      p.density = std::clamp (p.density + .1f * step, -8.f, 8.f);
    else if (at.modifiers == GDK_SHIFT_MASK)
      p.hardness = std::clamp (p.hardness + step, 0.f, 100.f);
    else
      return false;
    send (p);
    return true;
  }

  void
  overlay (GtkSnapshot *snapshot, const canvas_frame &f) const
  {
    const auto current = context.find<graduatednd_settings> (id);
    const auto view = f.project (id);
    if (!current || !view)
      return;
    const auto points
        = active ? std::optional (active->preview) : line (*current);
    if (!points)
      return;
    const auto [a, b] = screen (*points, *view, f);
    const double length = std::hypot (b.x - a.x, b.y - a.y);
    if (length == 0)
      return;
    const auto rect
        = GRAPHENE_RECT_INIT (float (f.map.origin.x), float (f.map.origin.y),
                              float (f.map.bounds.width * f.map.scale),
                              float (f.map.bounds.height * f.map.scale));
    auto *cr = gtk_snapshot_append_cairo (snapshot, &rect);
    const overlay_color color;
    const auto selected = active ? active->which : hovered;
    cairo_set_line_cap (cr, CAIRO_LINE_CAP_ROUND);
    cairo_move_to (cr, a.x, a.y);
    cairo_line_to (cr, b.x, b.y);
    cairo_set_line_width (cr, selected == handle::line ? 5 : 3);
    color.set (cr, false, .8);
    cairo_stroke_preserve (cr);
    cairo_set_line_width (cr, selected == handle::line ? 2 : 1);
    color.set (cr, true, .8);
    cairo_stroke (cr);

    const double size = std::min (extent (f), length / 2);
    const double dx = (b.x - a.x) * size / length,
                 dy = (b.y - a.y) * size / length;
    const auto node = [&] (pixel_point at, double sign, handle h)
      {
        cairo_move_to (cr, at.x, at.y);
        cairo_line_to (cr, at.x + sign * dx, at.y + sign * dy);
        cairo_line_to (cr, at.x + sign * dx / 2 - dy,
                       at.y + sign * dy / 2 + dx);
        cairo_close_path (cr);
        const double alpha = selected == h ? 1 : .5;
        color.set (cr, true, alpha);
        cairo_fill_preserve (cr);
        color.set (cr, false, alpha);
        cairo_stroke (cr);
      };
    node (a, 1, handle::first);
    node (b, -1, handle::last);
    cairo_destroy (cr);
  }

  void
  leave ()
  {
    gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (button), false);
  }

  void
  take (bool wanted)
  {
    if (wanted == bool (claim))
      return;
    if (!wanted)
      {
        hovered = handle::none;
        placed.reset ();
        auto releasing = std::move (claim);
        return;
      }
    const auto *item = context.find (id);
    if (!attached || !item)
      return;
    if (!item->enabled)
      context.actions.send (context.editor.id (), set_enabled{ id, true });
    const auto call = [weak = weak_from_this ()] (auto run)
      {
        return [weak, run] (auto &&...args)
          {
            using result = decltype (std::invoke (
                run, std::declval<controls &> (), args...));
            if (const auto s = weak.lock (); s && s->attached)
              return std::invoke (run, *s, args...);
            return result ();
          };
      };
    claim = context.take_canvas (
        { .drag = call (&controls::drag),
          .hover = call (&controls::hover),
          .scroll = call (&controls::scroll),
          .overlay = call (&controls::overlay),
          .key
          = call ([] (controls &s, tool_key key)
                    { return key == tool_key::accept && (s.leave (), true); }),
          .ended = call (&controls::leave),
          .secondary_drag = call (&controls::drag) });
  }

  void
  unbind ()
  {
    finish (true);
    take (false);
    attached = false;
  }
};
}

panel_content
graduatednd_panel (const panel_context &context, instance_id id)
{
  auto panel = field_panel (context, id);
  add_tint_picker (panel, "hue", "saturation", _ ("pick filter color"));
  if (!context.take_canvas)
    return panel;
  auto *button = gtk_toggle_button_new_with_label (_ ("edit graduation"));
  gtk_widget_set_tooltip_text (
      button, _ ("drag an endpoint to rotate, drag the line to move it\n"
                 "right-drag to draw a line, ctrl+scroll for density, "
                 "shift+scroll for hardness"));
  gtk_box_append (GTK_BOX (panel.widget), button);
  auto s = std::make_shared<controls> (context, id, button);
  gtk::on (button, "toggled",
           [weak = std::weak_ptr (s)] (GtkToggleButton *toggle)
             {
               if (const auto s = weak.lock (); s && s->attached)
                 s->take (gtk_toggle_button_get_active (toggle));
             });
  panel.refresh
      = [s, refresh = std::move (panel.refresh)] (const instance &item)
    {
      refresh (item);
      if (s->placed)
        {
          const auto p = item.params.as<graduatednd_settings> ();
          if (s->placed->rotation != p.rotation
              || s->placed->offset != p.offset)
            s->placed.reset ();
        }
      if (s->claim)
        s->claim->redraw ();
    };
  panel.unbind = [s, unbind = std::move (panel.unbind)]
    {
      s->unbind ();
      unbind ();
    };
  return panel;
}
}
