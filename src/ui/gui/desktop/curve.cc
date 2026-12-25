/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/desktop/curve.h"
#include "ui/dtgtk/paint.hpp"

#include <algorithm>
#include <cmath>
#include <memory>
#include <stdexcept>
#include <utility>

namespace dt
{
namespace
{
constexpr char key[] = "dt-curve-editor";
constexpr double inset = 8;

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
    if (selected == 0 || selected + 1 == points.size ())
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
        if (phase == drag_phase::cancel)
          points.swap (initial);
        initial.clear ();
        refresh ();
        emit (phase);
      }
  }

  bool
  press (guint keyval, GdkModifierType modifiers)
  {
    if (!initial.empty ())
      return false;
    auto p = points[selected];
    const double step = modifiers & GDK_CONTROL_MASK ? .001 : .01;
    switch (keyval)
      {
      case GDK_KEY_Up:
        p.y += step;
        break;
      case GDK_KEY_Down:
        p.y -= step;
        break;
      case GDK_KEY_Left:
        p.x -= step;
        break;
      case GDK_KEY_Right:
        p.x += step;
        break;
      case GDK_KEY_Page_Up:
      case GDK_KEY_Page_Down:
        selected
            = (selected + (keyval == GDK_KEY_Page_Up ? 1 : points.size () - 1))
              % points.size ();
        refresh ();
        return true;
      default:
        return false;
      }
    initial = points;
    emit (drag_phase::begin);
    move (p);
    if (!initial.empty ())
      {
        initial.clear ();
        emit (drag_phase::end);
      }
    return true;
  }

  void
  draw (const paint_context &ctx) const
  {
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
  g_object_set_data (G_OBJECT (state->widget), key, state.get ());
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

void
set_curve (GtkWidget *curve, curve_points points)
{
  _validate (points);
  auto &state
      = *static_cast<graph *> (g_object_get_data (G_OBJECT (curve), key));
  state.points = std::move (points);
  state.selected = std::min (state.selected, state.points.size () - 1);
  state.refresh ();
}

void
unbind_curve (GtkWidget *curve)
{
  auto &state
      = *static_cast<graph *> (g_object_get_data (G_OBJECT (curve), key));
  if (!state.initial.empty ())
    state.drag (drag_phase::cancel, {});
  state.changed.reset ();
  unbind_input (curve);
}
}
