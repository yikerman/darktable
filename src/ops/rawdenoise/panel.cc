/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/rawdenoise/panel.hpp"
#include "ops/rawdenoise/settings.h"
#include "ui/dtgtk/paint.hpp"
#include "ui/gtk_ffi.hpp"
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
const setting<int> graph_height{ "plugins/darkroom/rawdenoise",
                                 "graphheight",
                                 N_ ("height of raw denoise wavelets"),
                                 200,
                                 100,
                                 300 };

struct graph_size
{
  double width, height;

  graph_size (int width, int height)
      : width (std::max (1, width - 2 * inset)),
        height (std::max (1, height - 2 * inset))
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

const setting<int> tab{
  "plugins/darkroom/rawdenoise", "gui_channel", N_ ("channel"), 0, 0, 3
};

struct graph
{
  panel_context context;
  instance_id id;
  GtkWidget *area = nullptr;
  int height = context.preferences ? context.preferences->get (graph_height)
                                   : graph_height.initial;
  rawdenoise_settings start{};
  std::optional<gesture> editing{};
  std::optional<int> resizing{};
  GtkNotebook *tabs = nullptr;
  int channel
      = context.preferences ? context.preferences->get (tab) : tab.initial;
  gtk::connections links{};
  bool hover = false, handle_hover = false;
  float x = 0, pick = 0, radius = .1f;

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
    if (editing || resizing || !context.find (id))
      return;
    const graph_size box (gtk_widget_get_width (area), allocated_height ());
    x = box.x (p.x);
    handle_hover = p.y >= allocated_height () - handle;
    hover = !handle_hover;
    gtk_widget_set_cursor_from_name (area,
                                     handle_hover ? "ns-resize" : nullptr);
    gtk_widget_queue_draw (area);
  }

  void
  leave ()
  {
    if (editing || resizing)
      return;
    hover = handle_hover = false;
    gtk_widget_set_cursor_from_name (area, nullptr);
    gtk_widget_queue_draw (area);
  }

  void
  replace (const rawdenoise_settings &p)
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
    if (auto current = context.find<rawdenoise_settings> (id))
      {
        current->bands[channel] = rawdenoise_settings::neutral;
        replace (*current);
      }
  }

  void
  drag (drag_phase phase, pointer_sample p)
  {
    const graph_size box (gtk_widget_get_width (area), allocated_height ());
    if (phase == drag_phase::begin)
      {
        const auto current = context.find<rawdenoise_settings> (id);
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
        pick = rawdenoise_curve (start.bands[channel], x) - box.y (p.y);
        editing = context.actions.begin (context.editor.id (), id);
      }
    else if (phase == drag_phase::update)
      {
        if (resizing)
          resize (std::lround (p.y + .5 * handle));
        else if (editing)
          {
            auto next = start;
            next.bands[channel] = rawdenoise_adjust (
                start.bands[channel], x, box.y (p.y) + pick, radius);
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
    else if (p.modifiers == GDK_ALT_MASK)
      gtk_notebook_set_current_page (tabs,
                                     std::clamp (channel + int (dy), 0, 3));
    else
      radius = std::clamp (radius * (1.f - .1f * float (dy)), .04f, 1.f);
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
    pango_font_description_set_absolute_size (font, .08 * h * PANGO_SCALE);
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
    label (C_ ("graph", "coarse"), .02, .5, true);
    label (_ ("fine"), .98, .5, true);
    label (_ ("smooth"), .5, .08, false);
    label (_ ("noisy"), .5, .97, false);
  }

  void
  paint (const paint_context &ctx) const
  {
    const auto p = context.find<rawdenoise_settings> (id);
    if (!p)
      return;
    const graph_size box (ctx.width, ctx.height);
    const double w = box.width, h = box.height;
    auto *cr = ctx.cr;
    cairo_set_source_rgb (cr, .2, .2, .2);
    cairo_paint (cr);
    if (hover || handle_hover || editing || resizing)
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

    const auto trace
        = [&] (const rawdenoise_settings::curve &curve, bool reverse)
      {
        for (int i = 0; i < graph_samples; ++i)
          {
            const int j = reverse ? graph_samples - 1 - i : i;
            const double t = double (j) / (graph_samples - 1);
            cairo_line_to (cr, w * t, h * (1 - rawdenoise_curve (curve, t)));
          }
      };
    cairo_set_line_width (cr, 2);
    for (int i = 1; i <= 4; ++i)
      {
        const int c = (channel + i) % 4;
        cairo_set_source_rgba (cr, c == 0 || c == 1 ? .7 : .1,
                               c == 0 || c == 2 ? .7 : .1,
                               c == 0 || c == 3 ? .7 : .1, i == 4 ? 1 : .3);
        trace (p->bands[c], false);
        cairo_stroke (cr);
      }
    const auto &curve = p->bands[channel];
    cairo_set_source_rgb (cr, .7, .7, .7);
    cairo_set_line_width (cr, 1);
    for (int i = 0; i < 5; ++i)
      {
        cairo_arc (cr, w * i / 4, h * (1 - curve[i]), 3, 0,
                   2 * std::numbers::pi);
        cairo_stroke (cr);
      }
    if (hover || editing)
      {
        cairo_set_source_rgba (cr, .7, .7, .7, .6);
        trace (rawdenoise_adjust (curve, x, 1, radius), false);
        trace (rawdenoise_adjust (curve, x, 0, radius), true);
        cairo_close_path (cr);
        cairo_fill (cr);
        cairo_set_source_rgba (cr, .9, .9, .9, .5);
        cairo_arc (cr, x * w, h * (1 - rawdenoise_curve (curve, x)),
                   radius * w, 0, 2 * std::numbers::pi);
        cairo_stroke (cr);
      }
    labels (cr, box);
  }
};
}

GtkWidget *
rawdenoise_unavailable ()
{
  return gtk_label_new (_ ("raw denoising\nonly works for raw images."));
}

panel_content
rawdenoise_panel (const panel_context &context, instance_id id)
{
  if (context.editor.current ()->input.kind == input_kind::rgb)
    return { rawdenoise_unavailable () };
  auto fields = field_panel (context, id);
  const auto state = std::make_shared<graph> (graph{ context, id });
  auto *area = drawing_area (_ ("raw denoise graph"), 0, state->height,
                             [state] (const paint_context &ctx)
                               { state->paint (ctx); });
  state->area = area;
  gtk_widget_set_focusable (area, true);
  gtk_widget_set_tooltip_text (area, _ ("shift+alt+scroll to resize"));
  gtk_box_prepend (GTK_BOX (fields.widget), area);
  auto *tabs = gtk_notebook_new ();
  gtk_widget_add_css_class (tabs, "operation-tabs");
  state->tabs = GTK_NOTEBOOK (tabs);
  gtk_notebook_set_show_border (state->tabs, false);
  gtk_accessible_update_property (
      GTK_ACCESSIBLE (tabs), GTK_ACCESSIBLE_PROPERTY_LABEL, _ ("channel"), -1);
  for (auto *text : { _ ("all"), _ ("R"), _ ("G"), _ ("B") })
    {
      auto *label = gtk_label_new (text);
      auto *page = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);
      gtk_notebook_append_page (state->tabs, page, label);
      g_object_set (gtk_notebook_get_page (state->tabs, page), "tab-expand",
                    true, nullptr);
    }
  gtk_box_prepend (GTK_BOX (fields.widget), tabs);
  gtk_notebook_set_current_page (state->tabs, state->channel);
  state->links.push_back (
      gtk::connect (state->tabs, "switch-page",
                    [state] (GtkNotebook *, GtkWidget *, guint page)
                      {
                        if (!state->context.find (state->id))
                          return;
                        state->channel = int (page);
                        if (auto *prefs = state->context.preferences)
                          prefs->set (tab, state->channel);
                        gtk_widget_queue_draw (state->area);
                      }));
  bind_input (
      area, { .drag = [state] (auto phase, auto p) { state->drag (phase, p); },
              .motion = [state] (auto p) { state->motion (p); },
              .leave = [state] { state->leave (); },
              .scroll = [state] (auto p, double, double dy)
                { return state->scroll (p, dy); },
              .double_click = [state] (auto p) { state->reset (p); },
              .discrete = true });
  fields.unbind = [state, area, unbind = std::move (fields.unbind)]
    {
      state->links.clear ();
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
