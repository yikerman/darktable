/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/denoise_curve.h"
#include "ui/dtgtk/paint.hpp"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/settings.hpp"
#include "ui/panels/operation_gui.hpp"

#include <algorithm>
#include <cmath>
#include <glib/gi18n.h>
#include <numbers>
#include <utility>

namespace dt
{
template <operation_settings T> struct denoise_graph
{
  static constexpr int inset = 5, handle = 5, graph_samples = 64;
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

  using curve_type = std::remove_cvref_t<decltype (T{}.bands[0])>;
  static constexpr int knots = curve_type{}.size ();
  static curve_type
  adjust (curve_type values, double x, double y, double radius)
  {
    brush_denoise (values, x, y, radius);
    return values;
  }
  const setting<int> &graph_height;
  const setting<int> *saved_tab;
  panel_context context;
  instance_id id;
  GtkWidget *area = nullptr;
  int height = context.preferences ? context.preferences->get (graph_height)
                                   : graph_height.initial;
  T start{};
  std::optional<gesture> editing{};
  std::optional<int> resizing{};
  GtkNotebook *rgb = nullptr, *yuv = nullptr;
  int channel = saved_tab && context.preferences
                    ? context.preferences->get (*saved_tab)
                    : 0;
  gtk::connections links{};
  bool hover = false, handle_hover = false;
  float x = 0, pick = 0, radius = .5f / knots;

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
  replace (const T &p)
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
    if (auto current = context.find<T> (id))
      {
        current->bands[channel] = T{}.bands[channel];
        replace (*current);
      }
  }

  void
  drag (drag_phase phase, pointer_sample p)
  {
    const graph_size box (gtk_widget_get_width (area), allocated_height ());
    if (phase == drag_phase::begin)
      {
        const auto current = context.find<T> (id);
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
        pick = denoise_curve (start.bands[channel], x) - box.y (p.y);
        editing = context.actions.begin (context.editor.id (), id);
      }
    else if (phase == drag_phase::update)
      {
        if (resizing)
          resize (std::lround (p.y + .5 * handle));
        else if (editing)
          {
            auto next = start;
            next.bands[channel]
                = adjust (start.bands[channel], x, box.y (p.y) + pick, radius);
            replace (next);
          }
      }
    else
      {
        const bool cancel = phase == drag_phase::cancel;
        if (const auto previous = std::exchange (resizing, {}))
          resize (cancel ? *previous : height, !cancel);
        if (const auto token = std::exchange (editing, {}))
          context.actions.send (token->session, end_drag{ *token, cancel });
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
      {
        auto *tabs = channel < 4 ? rgb : yuv;
        gtk_notebook_set_current_page (
            tabs, std::clamp (gtk_notebook_get_current_page (tabs) + int (dy),
                              0, gtk_notebook_get_n_pages (tabs) - 1));
      }
    else
      radius
          = std::clamp (radius * (1.f - .1f * float (dy)), .2f / knots, 1.f);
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
    const auto p = context.find<T> (id);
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

    const auto trace = [&] (const curve_type &curve, bool reverse)
      {
        for (int i = 0; i < graph_samples; ++i)
          {
            const int j = reverse ? graph_samples - 1 - i : i;
            const double t = double (j) / (graph_samples - 1);
            cairo_line_to (cr, w * t, h * (1 - denoise_curve (curve, t)));
          }
      };
    cairo_set_line_width (cr, 2);
    constexpr std::array<std::array<double, 3>, 6> colors{ { { .7, .7, .7 },
                                                             { .7, .1, .1 },
                                                             { .1, .7, .1 },
                                                             { .1, .1, .7 },
                                                             { .7, .7, .7 },
                                                             { .8, .4, 0 } } };
    const int first = channel < 4 ? 0 : 4, channels = first ? 2 : 4;
    for (int i = 1; i <= channels; ++i)
      {
        const int c = first + (channel + i) % channels;
        const auto [r, g, b] = colors[c];
        cairo_set_source_rgba (cr, r, g, b, i == channels ? 1 : .3);
        trace (p->bands[c], false);
        cairo_stroke (cr);
      }
    const auto &curve = p->bands[channel];
    cairo_set_source_rgb (cr, .7, .7, .7);
    cairo_set_line_width (cr, 1);
    for (int i = 0; i < knots; ++i)
      {
        cairo_arc (cr, w * i / (knots - 1), h * (1 - curve[i]), 3, 0,
                   2 * std::numbers::pi);
        cairo_stroke (cr);
      }
    if (hover || editing)
      {
        cairo_set_source_rgba (cr, .7, .7, .7, .6);
        trace (adjust (curve, x, 1, radius), false);
        trace (adjust (curve, x, 0, radius), true);
        cairo_close_path (cr);
        cairo_fill (cr);
        cairo_set_source_rgba (cr, .9, .9, .9, .5);
        cairo_arc (cr, x * w, h * (1 - denoise_curve (curve, x)), radius * w,
                   0, 2 * std::numbers::pi);
        cairo_stroke (cr);
      }
    labels (cr, box);
  }

  void
  show (bool enabled, bool chroma, bool reset = false)
  {
    if (reset || chroma != (channel >= 4))
      {
        channel = chroma ? 4 : 0;
        gtk_notebook_set_current_page (chroma ? yuv : rgb, 0);
      }
    gtk_widget_set_visible (GTK_WIDGET (rgb), enabled && !chroma);
    if (yuv)
      gtk_widget_set_visible (GTK_WIDGET (yuv), enabled && chroma);
    gtk_widget_set_visible (area, enabled);
    gtk_widget_queue_draw (area);
  }

  void
  unbind ()
  {
    links.clear ();
    unbind_input (area);
    gtk_drawing_area_set_draw_func (GTK_DRAWING_AREA (area), nullptr, nullptr,
                                    nullptr);
  }

  GtkNotebook *
  tabs (std::initializer_list<const char *> names, int first)
  {
    auto *widget = gtk_notebook_new ();
    gtk_widget_add_css_class (widget, "operation-tabs");
    auto *book = GTK_NOTEBOOK (widget);
    gtk_notebook_set_show_border (book, false);
    gtk_accessible_update_property (GTK_ACCESSIBLE (widget),
                                    GTK_ACCESSIBLE_PROPERTY_LABEL,
                                    _ ("channel"), -1);
    for (auto text : names)
      {
        auto *page = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);
        gtk_notebook_append_page (book, page, gtk_label_new (text));
        g_object_set (gtk_notebook_get_page (book, page), "tab-expand", true,
                      nullptr);
      }
    if (!first)
      gtk_notebook_set_current_page (book, channel);
    links.push_back (
        gtk::connect (book, "switch-page",
                      [this, first] (GtkNotebook *, GtkWidget *, guint page)
                        {
                          if (context.find (id))
                            {
                              channel = first + int (page);
                              if (saved_tab && context.preferences)
                                context.preferences->set (*saved_tab, channel);
                              gtk_widget_queue_draw (area);
                            }
                        }));
    return book;
  }

  void
  insert (GtkBox *box, GtkWidget *after, const char *label)
  {
    area = drawing_area (label, 0, height,
                         [this] (const paint_context &ctx) { paint (ctx); });
    gtk_widget_set_focusable (area, true);
    gtk_widget_set_tooltip_text (area, _ ("shift+alt+scroll to resize"));
    rgb = tabs ({ _ ("all"), _ ("R"), _ ("G"), _ ("B") }, 0);
    gtk_box_insert_child_after (box, GTK_WIDGET (rgb), after);
    after = GTK_WIDGET (rgb);
    if constexpr (T{}.bands.size () == 6)
      {
        yuv = tabs ({ _ ("luma"), _ ("chroma") }, 4);
        gtk_box_insert_child_after (box, GTK_WIDGET (yuv), after);
        after = GTK_WIDGET (yuv);
      }
    gtk_box_insert_child_after (box, area, after);
    bind_input (area,
                { .drag = [this] (drag_phase phase, pointer_sample p)
                    { drag (phase, p); },
                  .motion = [this] (pointer_sample p) { motion (p); },
                  .leave = [this] { leave (); },
                  .scroll = [this] (pointer_sample p, double, double dy)
                    { return scroll (p, dy); },
                  .double_click = [this] (pointer_sample p) { reset (p); },
                  .discrete = true });
  }
};
}
