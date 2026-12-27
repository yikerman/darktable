/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/desktop/curve.h"
#include "ui/gtk_ffi.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <memory>
#include <numbers>
#include <optional>
#include <stdexcept>
#include <utility>

namespace dt
{
namespace
{
constexpr int handle = 5;

struct resize_state
{
  bool inside = false, hover = false, square = false;
  std::optional<int> start{};
  gtk::source pending{};

  bool
  on_handle (GtkWidget *area, pointer_sample p) const
  {
    return p.y >= gtk_widget_get_height (area) - handle;
  }
};

constexpr double inset = 8;

double
_speed (GdkModifierType modifiers)
{
  return modifiers & GDK_SHIFT_MASK     ? 10.
         : modifiers & GDK_CONTROL_MASK ? .1
                                        : 1.;
}

double
_display (double value, double base)
{
  return base > 0 ? std::log1p (base * value) / std::log1p (base) : value;
}

double
_linear (double value, double base)
{
  return base > 0 ? std::expm1 (value * std::log1p (base)) / base : value;
}

void
_validate (const curve_points &points)
{
  double previous = -1;
  if (points.size () < 2)
    throw std::invalid_argument ("missing curve endpoints");
  for (auto p : points)
    {
      if (!(p.x > previous && p.x >= 0 && p.x <= 1 && p.y >= 0 && p.y <= 1))
        throw std::invalid_argument ("invalid curve coordinates");
      previous = p.x;
    }
}

struct graph
{
  GtkWidget *widget;
  curve_points points, initial;
  std::size_t selected = 0;
  std::shared_ptr<const curve_change> changed;
  std::function<void ()> reset{};
  std::optional<curve_view> view{};
  knot last{}, offset{};
  double zoom = 1;
  bool zooming = false;
  std::optional<knot> pan{};
  bool active = false, removed = false;

  knot
  display (knot point) const
  {
    return { (_display (point.x, view->log_x) - offset.x) * zoom,
             (_display (point.y, view->log_y) - offset.y) * zoom };
  }

  knot
  linear (knot point) const
  {
    return { _linear (point.x / zoom + offset.x, view->log_x),
             _linear (point.y / zoom + offset.y, view->log_y) };
  }

  knot
  position (pointer_sample p) const
  {
    return {
      std::clamp ((p.x - 1) / std::max (1, gtk_widget_get_width (widget) - 2),
                  0., 1.),
      1
          - std::clamp ((p.y - 1)
                            / std::max (1, gtk_widget_get_height (widget) - 2),
                        0., 1.)
    };
  }

  void
  hover (pointer_sample p)
  {
    last = position (p);
    double nearest = .04;
    active = false;
    for (std::size_t i = 0; i < points.size (); ++i)
      {
        const auto node = display (points[i]);
        const auto distance = std::hypot (last.x - node.x, last.y - node.y);
        if (distance < nearest)
          {
            selected = i;
            active = true;
            nearest = distance;
          }
      }
    if (active)
      gtk_widget_grab_focus (widget);
    refresh ();
  }

  void
  erase ()
  {
    points.erase (points.begin () + selected);
    selected = std::min (selected, points.size () - 1);
    active = false;
    removed = true;
  }

  void
  insert (knot p, bool on_curve)
  {
    p.x = std::clamp (p.x, 0., 1.);
    p.y = std::clamp (p.y, 0., 1.);
    if (points.size () == max_curve_points)
      return;
    const auto slot = std::ranges::lower_bound (points, p.x, {}, &knot::x);
    const auto gap = view->style != curve_style::rgb && on_curve ? .025 : 0.;
    if ((slot != points.begin () && float (p.x) - float ((slot - 1)->x) <= gap)
        || (slot != points.end () && float (slot->x) - float (p.x) <= gap))
      return;
    if (on_curve)
      {
        p.y = spline (points, view->method, p.x);
        if (p.y < 0 || p.y > 1)
          return;
      }
    selected = slot - points.begin ();
    points.insert (slot, p);
    active = true;
    refresh ();
    emit (drag_phase::update);
  }

  void
  begin ()
  {
    initial = points;
    removed = false;
    emit (drag_phase::begin);
  }

  void
  finish (bool cancel)
  {
    if (initial.empty ())
      return;
    if (cancel)
      {
        points.swap (initial);
        selected = std::min (selected, points.size () - 1);
        active = false;
      }
    initial.clear ();
    refresh ();
    emit (cancel ? drag_phase::cancel : drag_phase::end);
  }

  void
  secondary (pointer_sample sample)
  {
    if (!initial.empty ())
      return;
    hover (sample);
    if (!active)
      return;
    begin ();
    if (initial.empty ())
      return;
    if (selected == 0 || selected + 1 == points.size ())
      {
        const auto end = selected == 0 ? 0. : 1.;
        points[selected] = { end, end };
      }
    else
      erase ();
    emit (drag_phase::update);
    finish (false);
  }

  void
  shift (knot target)
  {
    const double limit = 1 - 1 / zoom;
    offset = { std::clamp (target.x, 0., limit),
               std::clamp (target.y, 0., limit) };
    refresh ();
  }

  bool
  scroll (pointer_sample p, double dy)
  {
    if (!initial.empty () || dy == 0 || pan)
      return false;
    if (zooming)
      {
        const auto mouse = position (p);
        const auto before = linear (mouse);
        zoom = std::clamp (zoom * (1 - .1 * dy), 1., 65536.);
        shift ({ before.x - mouse.x / zoom, before.y - mouse.y / zoom });
        return true;
      }
    if (!active)
      return false;
    auto point = points[selected];
    point.y -= .001 * dy * _speed (p.modifiers);
    begin ();
    move (point);
    finish (false);
    return true;
  }

  bool
  event (GdkEvent *input)
  {
    const auto type = gdk_event_get_event_type (input);
    if (view->style != curve_style::rgb
        || (type != GDK_KEY_PRESS && type != GDK_KEY_RELEASE)
        || gdk_key_event_get_keyval (input) != GDK_KEY_a)
      return false;
    if (type == GDK_KEY_PRESS
        && (!initial.empty ()
            || gdk_event_get_modifier_state (input)
                   & gtk_accelerator_get_default_mod_mask ()))
      return false;
    zooming = type == GDK_KEY_PRESS;
    active = false;
    refresh ();
    return true;
  }

  void
  edit (drag_phase phase, pointer_sample sample)
  {
    if (zooming && phase == drag_phase::begin)
      {
        pan = offset;
        last = position (sample);
        return;
      }
    if (pan)
      {
        const auto next = position (sample);
        if (phase == drag_phase::update)
          shift ({ offset.x + (last.x - next.x) / zoom,
                   offset.y + (last.y - next.y) / zoom });
        if (phase == drag_phase::cancel)
          shift (*pan);
        if (phase == drag_phase::end || phase == drag_phase::cancel)
          pan.reset ();
        last = next;
        return;
      }
    if (phase == drag_phase::begin)
      {
        hover (sample);
        gtk_widget_grab_focus (widget);
        begin ();
        if (!initial.empty () && !active
            && sample.modifiers == GDK_CONTROL_MASK)
          insert (linear (last), true);
      }
    else if (phase == drag_phase::update && !initial.empty () && !removed)
      {
        const auto next = position (sample);
        if (active)
          {
            const auto point = points[selected];
            auto at = display (point);
            at.x += next.x - last.x;
            at.y += next.y - last.y;
            const auto target = linear (at);
            const auto speed = _speed (sample.modifiers);
            move ({ point.x + (target.x - point.x) * speed,
                    point.y + (target.y - point.y) * speed });
          }
        else
          insert (linear (next), false);
        last = next;
      }
    else if (phase == drag_phase::cancel || phase == drag_phase::end)
      finish (phase == drag_phase::cancel);
  }

  void
  refresh () const
  {
    gtk_accessible_update_property (GTK_ACCESSIBLE (widget),
                                    GTK_ACCESSIBLE_PROPERTY_VALUE_NOW,
                                    points[selected].y, -1);
    gtk_widget_queue_draw (widget);
  }

  void
  emit (drag_phase phase)
  {
    if (auto callback = changed)
      (*callback) (phase, selected, curve_points (points));
  }

  void
  move (knot p)
  {
    if (initial.empty ())
      return;
    auto &point = points[selected];
    if (view)
      {
        p.x = std::clamp (p.x, 0., 1.);
        const auto gap = view->style != curve_style::rgb ? 0. : .0025;
        if ((selected > 0
             && float (p.x) - float (points[selected - 1].x) <= gap)
            || (selected + 1 < points.size ()
                && float (points[selected + 1].x) - float (p.x) <= gap))
          {
            if (view->style != curve_style::rgb && points.size () > 2)
              {
                erase ();
                refresh ();
                emit (drag_phase::update);
              }
            return;
          }
      }
    else if (selected == 0 || selected + 1 == points.size ())
      p.x = point.x;
    else
      p.x = std::clamp (p.x, std::nextafter (points[selected - 1].x, 1.),
                        std::nextafter (points[selected + 1].x, 0.));
    p.y = std::clamp (p.y, 0., 1.);
    if (point == p)
      return;
    point = p;
    refresh ();
    emit (drag_phase::update);
  }

  void
  drag (drag_phase phase, pointer_sample sample)
  {
    const double w = std::max (1., gtk_widget_get_width (widget) - 2 * inset);
    const double h = std::max (1., gtk_widget_get_height (widget) - 2 * inset);
    const knot p{ (sample.x - inset) / w, 1 - (sample.y - inset) / h };
    if (phase == drag_phase::begin)
      {
        gtk_widget_grab_focus (widget);
        selected
            = std::ranges::min_element (
                  points, {}, [&] (knot q)
                    { return std::hypot (w * (p.x - q.x), h * (p.y - q.y)); })
              - points.begin ();
        initial = points;
        refresh ();
        emit (phase);
      }
    else if (phase == drag_phase::update)
      move (p);
    else
      {
        if (phase == drag_phase::end)
          move (p);
        if (initial.empty ())
          return;
        finish (phase == drag_phase::cancel);
      }
  }

  bool
  press (guint keyval, GdkModifierType modifiers)
  {
    if (!initial.empty ())
      return false;
    auto p = points[selected];
    const double step = view ? .001 * _speed (modifiers)
                             : (modifiers & GDK_CONTROL_MASK ? .001 : .01);
    switch (keyval)
      {
      case GDK_KEY_Up:
      case GDK_KEY_KP_Up:
        p.y += step;
        break;
      case GDK_KEY_Down:
      case GDK_KEY_KP_Down:
        p.y -= step;
        break;
      case GDK_KEY_Left:
      case GDK_KEY_KP_Left:
        p.x -= step;
        break;
      case GDK_KEY_Right:
      case GDK_KEY_KP_Right:
        p.x += step;
        break;
      case GDK_KEY_Page_Up:
      case GDK_KEY_Page_Down:
        active = true;
        selected
            = (selected + (keyval == GDK_KEY_Page_Up ? 1 : points.size () - 1))
              % points.size ();
        refresh ();
        return true;
      default:
        return false;
      }
    if (view && !active)
      return false;
    begin ();
    move (p);
    finish (false);
    return true;
  }

  void
  plot (paint_context ctx) const
  {
    auto *cr = ctx.cr;
    cairo_translate (cr, 1, 1);
    ctx.width -= 2;
    ctx.height -= 2;
    const double w = ctx.width, h = ctx.height;
    const bool lab = view->style == curve_style::lab;
    const bool base = view->style == curve_style::base;
    cairo_set_source_rgb (cr, .3, .3, .3);
    cairo_paint (cr);
    if (view->background)
      {
        cairo_save (cr);
        cairo_translate (cr, -w * offset.x * zoom,
                         h * (1 - zoom + offset.y * zoom));
        cairo_scale (cr, zoom, zoom);
        view->background (ctx);
        cairo_restore (cr);
      }
    cairo_set_source_rgb (cr, .1, .1, .1);
    cairo_rectangle (cr, 0, 0, w, h);
    cairo_stroke (cr);
    cairo_set_line_width (cr, .4);
    const std::array dash{ 4., 4. };
    for (int i = 1; i < 8; ++i)
      {
        if (view->style != curve_style::rgb && i % 2)
          continue;
        const auto p = display ({ i / 8., i / 8. });
        cairo_set_dash (cr, dash.data (), i % 2 ? 2 : 0, 0);
        cairo_move_to (cr, w * p.x, 0);
        cairo_line_to (cr, w * p.x, h);
        cairo_move_to (cr, 0, h * (1 - p.y));
        cairo_line_to (cr, w, h * (1 - p.y));
        cairo_stroke (cr);
      }
    cairo_set_dash (cr, nullptr, 0, 0);
    if (!base)
      {
        cairo_move_to (cr, -w * offset.x * zoom, h * (1 + offset.y * zoom));
        cairo_line_to (cr, w * (1 - offset.x) * zoom,
                       h * (1 - (1 - offset.y) * zoom));
        cairo_stroke (cr);
      }
    std::array<float, 256> samples;
    sample_curve (points, view->method, samples);
    const auto end = points.back ().x;
    const auto fit = curve_fit (samples, end);
    for (std::size_t i = 0; i < samples.size (); ++i)
      {
        const auto x = double (i) / (samples.size () - 1);
        const auto y = view->method == interpolation::linear
                               && (x < points.front ().x || x > end)
                           ? x
                       : x > end ? fit[1] * std::pow (x * fit[0], fit[2])
                                 : samples[i];
        const auto p = display ({ x, std::min (2., y) });
        cairo_line_to (cr, w * p.x, h * (1 - p.y));
      }
    cairo_set_source_rgb (cr, .9, .9, .9);
    cairo_set_line_width (cr, lab ? 3 : 2);
    cairo_stroke (cr);
    cairo_set_line_width (cr, lab ? 3 : 1);
    for (std::size_t i = 0; i < points.size (); ++i)
      {
        const auto p = display (points[i]);
        const bool highlight = active && selected == i;
        const auto gray = highlight || lab ? .9 : .6;
        cairo_set_source_rgb (cr, gray, gray, gray);
        cairo_arc (cr, w * p.x, h * (1 - p.y), (lab ? 4 : 3) + int (highlight),
                   0, 2 * std::numbers::pi);
        if (lab)
          {
            cairo_stroke_preserve (cr);
            cairo_set_source_rgb (cr, .3, .3, .3);
            cairo_fill (cr);
          }
        else
          cairo_stroke (cr);
      }
    if (active || zooming)
      {
        const auto node = points[selected];
        const double x = std::lerp (view->minimum, view->maximum, node.x);
        const double y = std::lerp (view->minimum, view->maximum, node.y);
        const auto text
            = zooming ? std::format ("zoom: {:.0f} x: {:.0f} y: {:.0f}",
                                     100 * (zoom - 1), 100 * offset.x,
                                     100 * offset.y)
              : base ? std::format ("{:.2f} / {:.2f} ( {:+.2f})", x, y, y - x)
                     : std::format ("{:.1f} / {:.1f} ( {:+.1f})", x, y, y - x);
        const auto ink = lab ? .9 : .1;
        cairo_set_source_rgb (cr, ink, ink, ink);
        cairo_select_font_face (cr, "sans", CAIRO_FONT_SLANT_NORMAL,
                                CAIRO_FONT_WEIGHT_BOLD);
        cairo_set_font_size (cr, w * .052);
        cairo_text_extents_t extents;
        cairo_text_extents (cr, text.c_str (), &extents);
        cairo_move_to (cr, .98 * w - extents.width - extents.x_bearing,
                       lab ? .02 * h - extents.y_bearing : .98 * h);
        cairo_show_text (cr, text.c_str ());
      }
  }

  void
  draw (const paint_context &ctx) const
  {
    if (view)
      {
        cairo_save (ctx.cr);
        plot (ctx);
        cairo_restore (ctx.cr);
        return draw_graph_handle (widget, ctx);
      }
    auto *cr = ctx.cr;
    const double w = ctx.width - 2 * inset, h = ctx.height - 2 * inset;
    cairo_translate (cr, inset, inset);
    cairo_set_line_width (cr, 1);
    auto color = ctx.color;
    color.alpha *= .25;
    gdk_cairo_set_source_rgba (cr, &color);
    for (int i = 0; i <= 4; ++i)
      {
        cairo_move_to (cr, w * i / 4, 0);
        cairo_line_to (cr, w * i / 4, h);
        cairo_move_to (cr, 0, h * i / 4);
        cairo_line_to (cr, w, h * i / 4);
      }
    cairo_stroke (cr);
    gdk_cairo_set_source_rgba (cr, &ctx.color);
    cairo_set_line_width (cr, 1.5);
    for (auto p : points)
      cairo_line_to (cr, w * p.x, h * (1 - p.y));
    cairo_stroke (cr);
    for (std::size_t i = 0; i < points.size (); ++i)
      {
        const auto p = points[i];
        cairo_arc (cr, w * p.x, h * (1 - p.y), i == selected ? 4.5 : 3, 0,
                   2 * G_PI);
        cairo_fill (cr);
      }
  }
};
}

void
draw_graph_handle (GtkWidget *area, const paint_context &ctx)
{
  const auto *state = gtk::attached<resize_state> (area);
  if (!state || !state->inside)
    return;
  auto *cr = ctx.cr;
  const double gray = state->hover || state->start ? .65 : .4;
  cairo_set_source_rgb (cr, gray, gray, gray);
  cairo_set_line_width (cr, .5 * handle);
  cairo_move_to (cr, ctx.width * .375, ctx.height - .75 * handle);
  cairo_line_to (cr, ctx.width * .625, ctx.height - .75 * handle);
  cairo_stroke (cr);
}

void
bind_graph (GtkWidget *area, graph_sizing size, input_handlers handlers)
{
  auto &state = gtk::attach<resize_state> (area);
  auto *graph = GTK_DRAWING_AREA (area);
  state.square = size.height == 0;
  if (state.square)
    gtk::on (
        graph, "resize",
        [&state] (GtkDrawingArea *widget, int width, int height)
          {
            // the sidebar ignores size requests made during allocation
            state.pending = {};
            if (state.square && !state.start && width != height)
              state.pending = gtk::idle (
                  [widget, width]
                    { gtk_drawing_area_set_content_height (widget, width); });
          });
  else
    gtk_drawing_area_set_content_height (graph, size.height);
  const auto resize
      = [graph, size = std::move (size), &state] (int h, bool commit)
    {
      state.pending = {};
      const int height = std::clamp (h, size.minimum, size.maximum);
      gtk_drawing_area_set_content_height (graph, height);
      if (commit)
        {
          state.square = false;
          if (size.save)
            size.save (height);
        }
    };
  const auto hover = [area, &state] (bool inside, bool on_handle)
    {
      state.inside = inside;
      state.hover = on_handle;
      gtk_widget_set_cursor_from_name (area,
                                       on_handle ? "ns-resize" : nullptr);
      gtk_widget_queue_draw (area);
    };
  handlers.motion = [area, &state, hover,
                     motion = std::move (handlers.motion)] (pointer_sample p)
    {
      hover (true, state.on_handle (area, p));
      if (!state.hover && motion)
        motion (p);
    };
  handlers.leave = [hover, leave = std::move (handlers.leave)]
    {
      hover (false, false);
      if (leave)
        leave ();
    };
  handlers.drag
      = [area, graph, &state, resize, hover,
         drag = std::move (handlers.drag)] (drag_phase phase, pointer_sample p)
    {
      if (phase == drag_phase::begin && state.on_handle (area, p))
        {
          state.pending = {};
          state.start = gtk_widget_get_height (area);
          hover (true, true);
        }
      else if (!state.start)
        drag (phase, p);
      else if (phase == drag_phase::update)
        resize (std::lround (p.y + .5 * handle), false);
      else
        {
          const auto start = std::exchange (state.start, {});
          if (phase == drag_phase::cancel)
            gtk_drawing_area_set_content_height (graph, *start);
          else
            resize (gtk_drawing_area_get_content_height (graph), true);
          hover (false, false);
        }
    };
  handlers.scroll = [graph, resize, scroll = std::move (handlers.scroll)] (
                        pointer_sample p, double dx, double dy)
    {
      if (p.modifiers != (GDK_SHIFT_MASK | GDK_ALT_MASK))
        return scroll && scroll (p, dx, dy);
      if (int (dy))
        resize (gtk_drawing_area_get_content_height (graph) + int (dy), true);
      return true;
    };
  if (handlers.double_click)
    handlers.double_click
        = [area, &state,
           click = std::move (handlers.double_click)] (pointer_sample p)
      {
        if (!state.on_handle (area, p))
          click (p);
      };
  bind_input (area, std::move (handlers));
}

GtkWidget *
curve_editor (const char *label, curve_points points, curve_change changed)
{
  _validate (points);
  auto state = std::make_shared<graph> ();
  state->widget = drawing_area (
      label, 130, 120, [state] (const paint_context &ctx)
        { state->draw (ctx); }, GTK_ACCESSIBLE_ROLE_SLIDER);
  gtk_widget_set_focusable (state->widget, true);
  gtk_accessible_update_property (GTK_ACCESSIBLE (state->widget),
                                  GTK_ACCESSIBLE_PROPERTY_VALUE_MIN, 0.,
                                  GTK_ACCESSIBLE_PROPERTY_VALUE_MAX, 1., -1);
  gtk::attach<std::shared_ptr<graph>> (state->widget, state);
  if (changed)
    state->changed
        = std::make_shared<const curve_change> (std::move (changed));
  state->points = std::move (points);
  state->refresh ();
  bind_input (state->widget,
              { .drag = [state] (drag_phase phase, pointer_sample sample)
                  { state->drag (phase, sample); },
                .key = [state] (guint code, GdkModifierType mods)
                  { return state->press (code, mods); } });
  return state->widget;
}

GtkWidget *
curve_editor (const char *label, curve_points points, curve_actions actions,
              curve_view view)
{
  if (!valid_curve (points))
    throw std::invalid_argument ("invalid curve coordinates");
  auto *widget
      = curve_editor (label, std::move (points), std::move (actions.changed));
  auto state = *gtk::attached<std::shared_ptr<graph>> (widget);
  state->reset = std::move (actions.reset);
  state->view = std::move (view);
  gtk_drawing_area_set_content_height (GTK_DRAWING_AREA (widget), 258);
  input_handlers handlers{
    .drag = [state] (auto phase, auto p) { state->edit (phase, p); },
    .motion = [state] (auto p) { state->hover (p); },
    .leave =
        [state]
      {
        state->active = false;
        state->zooming = false;
        state->refresh ();
      },
    .secondary = [state] (auto p) { state->secondary (p); },
    .scroll
    = [state] (auto p, double, double dy) { return state->scroll (p, dy); },
    .key = [state] (guint key, GdkModifierType mods)
      { return state->press (key, mods); },
    .double_click =
        [state] (auto)
      {
        state->active = false;
        if (auto reset = state->reset)
          reset ();
      },
    .discrete = true,
    // scrolling the focused graph into view must keep the selected knot
    .motion_on_enter = false,
    .event = [state] (GdkEvent *event) { return state->event (event); }
  };
  if (actions.size)
    bind_graph (widget, std::move (*actions.size), std::move (handlers));
  else
    bind_input (widget, std::move (handlers));
  return widget;
}

void
set_curve (GtkWidget *curve, curve_points points, curve_view view)
{
  if (!valid_curve (points))
    throw std::invalid_argument ("invalid curve coordinates");
  auto &state = **gtk::attached<std::shared_ptr<graph>> (curve);
  if (state.initial.empty () && state.points != points)
    state.active = false;
  state.view = std::move (view);
  set_curve (curve, std::move (points));
}

void
set_curve (GtkWidget *curve, curve_points points)
{
  _validate (points);
  auto &state = **gtk::attached<std::shared_ptr<graph>> (curve);
  state.points = std::move (points);
  state.selected = std::min (state.selected, state.points.size () - 1);
  state.refresh ();
}

void
unbind_curve (GtkWidget *curve)
{
  auto &state = **gtk::attached<std::shared_ptr<graph>> (curve);
  state.finish (true);
  state.changed.reset ();
  state.reset = {};
  if (state.view)
    state.view->background = {};
  unbind_input (curve);
}
}
