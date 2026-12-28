/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/vignette/geometry.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/guides.hpp"
#include "ui/panels/operation_gui.hpp"

#include <array>
#include <cmath>
#include <glib/gi18n.h>
#include <numbers>
#include <utility>

namespace dt::ops
{
namespace
{
enum class handle
{
  inner_x,
  inner_y,
  center,
  outer_x,
  outer_y
};

struct outline
{
  pixel_point center, axes;
  double inner, outer;

  pixel_point
  point (handle part) const
  {
    switch (part)
      {
      case handle::inner_x:
        return { center.x + axes.x * inner, center.y };
      case handle::inner_y:
        return { center.x, center.y - axes.y * inner };
      case handle::center:
        return center;
      case handle::outer_x:
        return { center.x + axes.x * outer, center.y };
      case handle::outer_y:
        return { center.x, center.y - axes.y * outer };
      }
    std::unreachable ();
  }
};

constexpr std::array handles{ handle::inner_x, handle::inner_y, handle::center,
                              handle::outer_x, handle::outer_y };

const char *
_cursor (handle part)
{
  switch (part)
    {
    case handle::inner_x:
    case handle::outer_x:
      return "ew-resize";
    case handle::inner_y:
    case handle::outer_y:
      return "ns-resize";
    case handle::center:
      return "move";
    }
  std::unreachable ();
}

std::optional<handle>
_hit (const outline &o, pointer_sample at)
{
  for (auto part : handles)
    {
      const auto p = o.point (part);
      if (std::hypot (p.x - at.x, p.y - at.y) <= 5)
        return part;
    }
  return {};
}

struct drag_start
{
  gesture token;
  handle part;
  vignette_settings settings;
  pixel_point pointer;

  vignette_settings
  move (pixel_rect frame, pixel_point to, bool lock_ratio) const
  {
    auto next = settings;
    const auto dx = to.x - pointer.x, dy = to.y - pointer.y;
    if (part == handle::center)
      {
        next.center_x = float (
            std::clamp (settings.center_x + 2 * dx / frame.width, -1., 1.));
        next.center_y = float (
            std::clamp (settings.center_y + 2 * dy / frame.height, -1., 1.));
        return next;
      }
    const auto axes = vignette_axes (frame, settings);
    const bool horizontal = part == handle::inner_x || part == handle::outer_x;
    const double step = horizontal ? dx : -dy;
    const double axis = horizontal ? axes.x : axes.y;
    if (part == handle::outer_x || part == handle::outer_y)
      {
        if (axis > 0)
          next.falloff_scale = float (std::clamp (
              settings.falloff_scale + 100 * step / axis, 0., 200.));
      }
    else if (settings.autoratio || lock_ratio)
      {
        if (axis > 0)
          next.scale = float (
              std::clamp (settings.scale + 100 * step / axis, 0., 200.));
      }
    else
      {
        const double max_axis = std::max (frame.width, frame.height);
        const double dragged
            = std::clamp (axis * settings.scale / 100 + step, 0., max_axis);
        const double fixed
            = (horizontal ? axes.y : axes.x) * settings.scale / 100;
        const double x = horizontal ? dragged : fixed;
        const double y = horizontal ? fixed : dragged;
        const double major = std::max (x, y);
        next.scale = float (200 * major / max_axis);
        if (major > 0)
          next.whratio = float (x <= y ? x / major : 2 - y / major);
      }
    return next;
  }
};

struct controls : std::enable_shared_from_this<controls>
{
  panel_context context;
  instance_id id;
  GtkWidget *ratio, *automatic, *tool;
  bool bound = true;
  std::shared_ptr<canvas_claim> claim;
  std::optional<handle> hovered;
  std::optional<drag_start> active;

  controls (const panel_context &context, instance_id id, GtkWidget *ratio,
            GtkWidget *automatic, GtkWidget *tool)
      : context (context), id (id), ratio (ratio), automatic (automatic),
        tool (tool)
  {
  }

  action_result
  send (const vignette_settings &p, std::optional<gesture> token = {})
  {
    return context.actions.send (
        context.editor.id (),
        replace_settings{ id, operation_values (p), token });
  }

  void
  set_automatic ()
  {
    if (!bound)
      return;
    auto p = context.find<vignette_settings> (id);
    const bool on = gtk_check_button_get_active (GTK_CHECK_BUTTON (automatic));
    if (p && p->autoratio != on)
      {
        p->autoratio = on;
        if (send (*p) == action_result::rejected)
          gtk_check_button_set_active (GTK_CHECK_BUTTON (automatic), !on);
      }
  }

  void
  refresh (const instance &item)
  {
    const auto p = item.params.as<vignette_settings> ();
    gtk_check_button_set_active (GTK_CHECK_BUTTON (automatic), p.autoratio);
    gtk_widget_set_sensitive (ratio, !p.autoratio);
    if (claim)
      claim->redraw ();
  }

  static outline
  screen_outline (const canvas_frame &frame, const edit_projection &view,
                  const vignette_settings &p)
  {
    const auto center = vignette_center (view.bounds, p);
    const auto axes = vignette_axes (view.bounds, p);
    const auto place = [&] (pixel_point local)
      {
        return frame.map.forward (view.forward (point_in<space::input>{
            view.bounds.x + local.x, view.bounds.y + local.y }));
      };
    const auto middle = place (center);
    const auto edge = place ({ center.x + axes.x, center.y + axes.y });
    return { middle,
             { edge.x - middle.x, edge.y - middle.y },
             p.scale / 100.,
             (p.scale + p.falloff_scale) / 100. };
  }

  void
  finish (bool cancel)
  {
    if (const auto drag = std::exchange (active, {}))
      context.actions.send (context.editor.id (),
                            end_drag{ drag->token, cancel });
  }

  bool
  drag (drag_phase phase, pointer_sample at, const canvas_frame &frame)
  {
    if (phase == drag_phase::cancel)
      {
        finish (true);
        return true;
      }
    const auto p = context.find<vignette_settings> (id);
    const auto view = project_control (frame, context, id);
    if (!p || !view)
      return false;
    const auto pointer = view->reverse (frame.map.reverse ({ at.x, at.y }));
    if (phase == drag_phase::begin)
      {
        const auto part = _hit (screen_outline (frame, *view, *p), at);
        if (!part)
          return false;
        const auto token = context.actions.begin (context.editor.id (), id);
        if (!token)
          return false;
        active = drag_start{ *token, *part, *p, pointer };
        return true;
      }
    if (active)
      send (active->move (view->bounds, pointer,
                          at.modifiers & GDK_CONTROL_MASK),
            active->token);
    if (phase == drag_phase::end)
      finish (false);
    return true;
  }

  void
  hover (std::optional<pointer_sample> at, const canvas_frame &frame)
  {
    const auto p = context.find<vignette_settings> (id);
    const auto view = project_control (frame, context, id);
    hovered = p && view && at ? _hit (screen_outline (frame, *view, *p), *at)
                              : std::nullopt;
    if (claim)
      {
        claim->set_cursor (hovered ? _cursor (*hovered) : nullptr);
        claim->redraw ();
      }
  }

  void
  overlay (GtkSnapshot *snapshot, const canvas_frame &frame) const
  {
    const auto p = context.find<vignette_settings> (id);
    const auto view = project_control (frame, context, id);
    if (!p || !view)
      return;
    const auto shape = screen_outline (frame, *view, *p);
    const auto [x, y] = shape.center;
    const double width = shape.outer * shape.axes.x + 12;
    const double height = shape.outer * shape.axes.y + 12;
    const auto bounds
        = GRAPHENE_RECT_INIT (float (x - width), float (y - height),
                              float (2 * width), float (2 * height));
    const auto selected = active ? std::optional (active->part) : hovered;
    const overlay_color color;
    auto *cr = gtk_snapshot_append_cairo (snapshot, &bounds);
    cairo_set_line_cap (cr, CAIRO_LINE_CAP_ROUND);
    for (const bool light : { false, true })
      {
        cairo_set_line_width (cr, light ? 1 : 3);
        color.set (cr, light, .8);
        cairo_move_to (cr, x - 10, y);
        cairo_line_to (cr, x + 10, y);
        cairo_move_to (cr, x, y - 10);
        cairo_line_to (cr, x, y + 10);
        cairo_stroke (cr);
        if (shape.axes.x > 0 && shape.axes.y > 0)
          for (const auto radius : { shape.inner, shape.outer })
            {
              cairo_save (cr);
              cairo_translate (cr, x, y);
              cairo_scale (cr, shape.axes.x, shape.axes.y);
              cairo_arc (cr, 0, 0, radius, 0, 2 * std::numbers::pi);
              cairo_restore (cr);
              cairo_stroke (cr);
            }
        for (const auto part : handles)
          {
            const auto node = shape.point (part);
            cairo_arc (cr, node.x, node.y, part == selected ? 6 : 4, 0,
                       2 * std::numbers::pi);
            cairo_stroke (cr);
          }
      }
    cairo_destroy (cr);
  }

  void
  take (bool wanted, bool activate)
  {
    if (!bound || wanted == bool (claim))
      return;
    const auto *p = context.find (id);
    if (!p)
      return;
    if (!wanted)
      {
        finish (true);
        claim.reset ();
        hovered.reset ();
        return;
      }
    if (activate && !p->enabled)
      context.actions.send (context.editor.id (), set_enabled{ id, true });
    const auto call = [weak = weak_from_this ()] (auto fn)
      {
        return [weak, fn] (auto &&...args)
          {
            using result
                = decltype (fn (std::declval<controls &> (), args...));
            if (const auto s = weak.lock (); s && s->bound)
              return fn (*s, args...);
            return result ();
          };
      };
    claim = context.take_canvas (
        { .drag
          = call ([] (controls &s, auto phase, auto at, const auto &frame)
                    { return s.drag (phase, at, frame); }),
          .hover = call ([] (controls &s, auto at, const auto &frame)
                           { s.hover (at, frame); }),
          .overlay
          = call ([] (const controls &s, GtkSnapshot *snapshot,
                      const auto &frame) { s.overlay (snapshot, frame); }),
          .view = call (
              [] (controls &s, render_options &options)
                { unframe (options, *s.context.editor.current (), s.id); }),
          .ended = call (
              [] (controls &s)
                {
                  gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (s.tool),
                                                false);
                }) });
  }

  void
  unbind ()
  {
    bound = false;
    finish (true);
    claim.reset ();
  }
};
}

panel_content
vignette_panel (const panel_context &context, instance_id id)
{
  auto panel = field_panel (context, id);
  auto *box = GTK_BOX (panel.widget);
  auto *heading = gtk_label_new (C_ ("section", "position / form"));
  gtk_widget_add_css_class (heading, "heading");
  gtk_box_insert_child_after (box, heading,
                              field_control (panel, "saturation"));

  const auto &fields = operation ("vignette").fields;
  const auto auto_field = std::ranges::find (
      fields, std::string_view ("autoratio"), &field_spec::key);
  auto *automatic = gtk_check_button_new_with_label (_ (auto_field->label));
  gtk_widget_set_tooltip_text (automatic, _ (auto_field->tooltip));
  gtk::attach<field_address> (automatic, id, auto_field->key);
  gtk_box_insert_child_after (box, automatic, field_control (panel, "shape"));

  auto *tool = gtk_toggle_button_new_with_label (_ ("edit vignette"));
  gtk_widget_set_visible (tool, bool (context.take_canvas));
  gtk_box_append (box, tool);
  auto state = std::make_shared<controls> (
      context, id, field_control (panel, "whratio"), automatic, tool);
  state->refresh (present (context.find (id)));
  const auto weak = std::weak_ptr (state);
  gtk::on (automatic, "toggled",
           [weak]
             {
               if (const auto s = weak.lock ())
                 s->set_automatic ();
             });
  gtk::on (panel.widget, "unmap",
           [weak]
             {
               if (const auto s = weak.lock (); s && s->bound)
                 gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (s->tool),
                                               false);
             });
  gtk::on (tool, "toggled",
           [weak]
             {
               if (const auto s = weak.lock ())
                 s->take (gtk_toggle_button_get_active (
                              GTK_TOGGLE_BUTTON (s->tool)),
                          true);
             });
  return {
    .widget = panel.widget,
    .unbind =
        [state, release = std::move (panel.unbind)]
      {
        state->unbind ();
        release ();
      },
    .refresh =
        [state, refresh = std::move (panel.refresh)] (const instance &item)
      {
        if (state->bound)
          {
            refresh (item);
            state->refresh (item);
          }
      },
    .primary = panel.primary,
    .focus =
        [state] (bool on)
      {
        if (state->context.take_canvas)
          {
            state->take (on, false);
            gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (state->tool), on);
          }
      }
  };
}
}
