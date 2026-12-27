/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "settings.h"
#include "ui/dtgtk/paint.hpp"
#include "ui/gui/settings.hpp"
#include "ui/panels/operation_gui.hpp"

#include <algorithm>
#include <cmath>
#include <glib/gi18n.h>
#include <numbers>
#include <utility>

namespace dt::ops
{
namespace
{
constexpr int inset = 5, handle = 5, graph_samples = 64;
const setting<int> graph_height{ "plugins/darkroom/lowlight",
                                 "graphheight",
                                 N_ ("lowlight graph height"),
                                 200,
                                 100,
                                 300 };

struct graph_size
{
  double width, height;

  graph_size (int width, int height)
      : width (std::max (1, width - 2 * inset)),
        height (std::max (1, height - 2 * inset - handle))
  {
  }

  float
  x (double position) const
  {
    return std::clamp ((position - inset) / width, 0., 1.);
  }

  float
  y (double position) const
  {
    return 1 - std::clamp ((position - inset) / height, 0., 1.);
  }
};

lowlight_settings
_brush (lowlight_settings p, float x, float y, float radius)
{
  for (std::size_t i = 0; i < p.transition_x.size (); ++i)
    {
      const float d = (x - p.transition_x[i]) / radius;
      p.transition_y[i] = std::lerp (p.transition_y[i], y, std::exp (-d * d));
    }
  return p;
}

struct graph
{
  panel_context context;
  instance_id id;
  GtkWidget *area = nullptr;
  int height = context.preferences ? context.preferences->get (graph_height)
                                   : graph_height.initial;
  lowlight_settings start{};
  std::optional<gesture> editing{};
  std::optional<int> resizing{};
  std::optional<std::size_t> selected{};
  bool hover = false, handle_hover = false;
  float x = 0, pick = 0, radius = 1.f / lowlight_knots{}.size ();

  int
  allocated_height () const
  {
    return gtk_widget_get_height (area);
  }

  void
  resize (int value, bool persist = false)
  {
    height = std::clamp (value, graph_height.minimum, graph_height.maximum);
    if (persist && context.preferences)
      context.preferences->set (graph_height, height);
    gtk_drawing_area_set_content_height (GTK_DRAWING_AREA (area), height);
  }

  void
  motion (pointer_sample p)
  {
    const auto settings = context.find<lowlight_settings> (id);
    if (!settings)
      return;
    const graph_size box (gtk_widget_get_width (area), allocated_height ());
    x = box.x (p.x);
    handle_hover = p.y >= allocated_height () - handle;
    hover = !handle_hover && p.y < box.height;
    selected.reset ();
    if (!hover && !handle_hover)
      {
        const auto &knots = settings->transition_x;
        selected = std::ranges::min_element (knots, {}, [this] (float v)
                                               { return std::abs (v - x); })
                   - knots.begin ();
      }
    gtk_widget_set_cursor_from_name (area,
                                     handle_hover ? "ns-resize" : nullptr);
    gtk_widget_queue_draw (area);
  }

  void
  leave ()
  {
    hover = handle_hover = false;
    selected.reset ();
    gtk_widget_set_cursor_from_name (area, nullptr);
    gtk_widget_queue_draw (area);
  }

  void
  replace (const lowlight_settings &p)
  {
    if (context.find (id))
      context.actions.send (context.editor.id (),
                            replace_settings{ id, p, editing });
  }

  void
  reset (pointer_sample p)
  {
    if (p.y >= allocated_height () - handle)
      return;
    if (auto current = context.find<lowlight_settings> (id))
      {
        const lowlight_settings defaults;
        current->transition_x = defaults.transition_x;
        current->transition_y = defaults.transition_y;
        replace (*current);
      }
  }

  void
  drag (drag_phase phase, pointer_sample p)
  {
    const graph_size box (gtk_widget_get_width (area), allocated_height ());
    if (phase == drag_phase::begin)
      {
        const auto current = context.find<lowlight_settings> (id);
        if (!current)
          return;
        motion (p);
        gtk_widget_grab_focus (area);
        if (handle_hover)
          {
            resizing = height;
            return;
          }
        start = *current;
        pick = lowlight_curve (start) (x) - box.y (p.y);
        editing = context.actions.begin (context.editor.id (), id);
      }
    else if (phase == drag_phase::update)
      {
        if (resizing)
          resize (std::lround (p.y + .5 * handle));
        else if (editing && !selected)
          replace (_brush (start, x, box.y (p.y) + pick, radius));
        else if (editing && *selected > 0
                 && *selected + 1 < start.transition_x.size ())
          {
            auto next = start;
            auto &knots = next.transition_x;
            const auto i = *selected;
            const float low = std::min (knots[i], knots[i - 1] + .001f);
            const float high = std::max (knots[i], knots[i + 1] - .001f);
            knots[i] = std::clamp (box.x (p.x), low, high);
            replace (next);
          }
      }
    else
      {
        const bool cancel = phase == drag_phase::cancel;
        if (const auto previous = std::exchange (resizing, {}))
          resize (cancel ? *previous : height, !cancel);
        if (const auto token = std::exchange (editing, {}))
          context.actions.send (context.editor.id (),
                                end_drag{ *token, cancel });
        if (p.x < 0 || p.y < 0 || p.x >= gtk_widget_get_width (area)
            || p.y >= allocated_height ())
          leave ();
        else
          motion (p);
      }
  }

  bool
  scroll (pointer_sample p, double dy)
  {
    if (dy == 0 || !context.find (id))
      return false;
    if (p.modifiers == (GDK_SHIFT_MASK | GDK_ALT_MASK))
      resize (height + int (dy), true);
    else
      radius = std::clamp (radius * (1.f - .1f * float (dy)),
                           .2f / lowlight_knots{}.size (), 1.f);
    gtk_widget_queue_draw (area);
    return true;
  }

  void
  labels (cairo_t *cr, graph_size box) const
  {
    const double w = box.width, h = box.height;
    g_autoptr (PangoLayout) layout
        = gtk_widget_create_pango_layout (area, nullptr);
    g_autoptr (PangoFontDescription) font
        = pango_font_description_copy (pango_context_get_font_description (
            pango_layout_get_context (layout)));
    pango_font_description_set_weight (font, PANGO_WEIGHT_BOLD);
    pango_font_description_set_absolute_size (font, .06 * h * PANGO_SCALE);
    pango_layout_set_font_description (layout, font);
    cairo_set_source_rgb (cr, .1, .1, .1);
    const auto label
        = [&] (const char *text, double x, double y, bool vertical)
      {
        pango_layout_set_text (layout, text, -1);
        PangoRectangle ink;
        pango_layout_get_pixel_extents (layout, &ink, nullptr);
        cairo_save (cr);
        if (vertical)
          {
            cairo_move_to (cr, x * w - (x < .5 ? ink.y : ink.height),
                           .5 * (h + ink.width));
            cairo_rotate (cr, -.5 * std::numbers::pi);
          }
        else
          cairo_move_to (cr, .5 * (w - ink.width), y * h - ink.height);
        pango_cairo_show_layout (cr, layout);
        cairo_restore (cr);
      };
    label (_ ("dark"), .02, .5, true);
    label (_ ("bright"), .98, .5, true);
    label (_ ("day vision"), .5, .08, false);
    label (_ ("night vision"), .5, .97, false);
  }

  void
  paint (const paint_context &ctx) const
  {
    const auto p = context.find<lowlight_settings> (id);
    if (!p)
      return;
    const graph_size box (ctx.width, ctx.height);
    const double w = box.width, h = box.height;
    auto *cr = ctx.cr;
    cairo_set_source_rgb (cr, .2, .2, .2);
    cairo_paint (cr);
    if (hover || selected || handle_hover || editing || resizing)
      {
        cairo_set_line_width (cr, .5 * handle);
        const double gray = handle_hover || resizing ? .65 : .4;
        cairo_set_source_rgb (cr, gray, gray, gray);
        cairo_move_to (cr, ctx.width * .375, ctx.height - .75 * handle);
        cairo_line_to (cr, ctx.width * .625, ctx.height - .75 * handle);
        cairo_stroke (cr);
      }
    cairo_translate (cr, inset, inset);
    cairo_set_source_rgb (cr, .3, .3, .3);
    cairo_rectangle (cr, 0, 0, w, h);
    cairo_fill_preserve (cr);
    cairo_set_source_rgb (cr, .1, .1, .1);
    cairo_set_line_width (cr, 1);
    cairo_stroke (cr);
    cairo_set_line_width (cr, .4);
    for (int i = 1; i < 8; ++i)
      {
        const double t = i / 8.;
        cairo_move_to (cr, w * t, 0);
        cairo_line_to (cr, w * t, h);
        cairo_move_to (cr, 0, h * t);
        cairo_line_to (cr, w, h * t);
      }
    cairo_stroke (cr);

    const auto trace = [&] (const lowlight_curve &curve, bool reverse)
      {
        for (int i = 0; i < graph_samples; ++i)
          {
            const int j = reverse ? graph_samples - 1 - i : i;
            cairo_line_to (cr, w * j / (graph_samples - 1),
                           h * (1 - curve.sample (j, graph_samples)));
          }
      };
    const lowlight_curve curve (*p);
    cairo_set_source_rgb (cr, .7, .7, .7);
    cairo_set_line_width (cr, 2);
    trace (curve, false);
    cairo_stroke (cr);
    cairo_set_line_width (cr, 1);
    for (std::size_t i = 0; i < p->transition_x.size (); ++i)
      {
        const double k = w * p->transition_x[i];
        cairo_set_source_rgb (cr, .6, .6, .6);
        cairo_move_to (cr, k - 3.5, h + 4);
        cairo_line_to (cr, k, h - 3);
        cairo_line_to (cr, k + 3.5, h + 4);
        cairo_close_path (cr);
        if (selected == i)
          cairo_fill (cr);
        else
          cairo_stroke (cr);
        cairo_set_source_rgb (cr, .7, .7, .7);
        cairo_arc (cr, k, h * (1 - p->transition_y[i]), 3, 0,
                   2 * std::numbers::pi);
        if (selected == i)
          cairo_fill (cr);
        else
          cairo_stroke (cr);
      }
    if (hover || editing)
      {
        cairo_set_source_rgba (cr, .7, .7, .7, .6);
        trace (lowlight_curve (_brush (*p, x, 1, radius)), false);
        trace (lowlight_curve (_brush (*p, x, 0, radius)), true);
        cairo_close_path (cr);
        cairo_fill (cr);
        cairo_set_source_rgba (cr, .9, .9, .9, .5);
        cairo_arc (cr, x * w, h * (1 - curve (x)), radius * w, 0,
                   2 * std::numbers::pi);
        cairo_stroke (cr);
      }
    labels (cr, box);
  }
};
}

panel_content
lowlight_panel (const panel_context &context, instance_id id)
{
  auto fields = field_panel (context, id);
  const auto state = std::make_shared<graph> (graph{ context, id });
  auto *area = drawing_area (_ ("day and night vision transition graph"), 0,
                             state->height, [state] (const paint_context &ctx)
                               { state->paint (ctx); });
  state->area = area;
  gtk_widget_set_focusable (area, true);
  gtk_widget_set_tooltip_text (area, _ ("shift+alt+scroll to resize"));
  gtk_box_prepend (GTK_BOX (fields.widget), area);
  bind_input (
      area, { .drag = [state] (auto phase, auto p) { state->drag (phase, p); },
              .motion = [state] (auto p) { state->motion (p); },
              .leave = [state] { state->leave (); },
              .scroll = [state] (auto p, double, double dy)
                { return state->scroll (p, dy); },
              .double_click = [state] (auto p) { state->reset (p); },
              .discrete = true });
  fields.unbind = [area, unbind = std::move (fields.unbind)]
    {
      unbind_input (area);
      gtk_drawing_area_set_draw_func (GTK_DRAWING_AREA (area), nullptr,
                                      nullptr, nullptr);
      unbind ();
    };
  fields.refresh
      = [area, refresh = std::move (fields.refresh)] (const instance &item)
    {
      refresh (item);
      gtk_widget_queue_draw (area);
    };
  return fields;
}
}
