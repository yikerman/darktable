/*
    This file is part of darktable,
    Copyright (C) 2010-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/atrous/settings.h"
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
constexpr double background = 94. / 255;
constexpr int inset = 5, handle = 5;
const setting<int> graph_height{ "plugins/darkroom/atrous",
                                 "graphheight",
                                 N_ ("height of contrast equalizer"),
                                 200,
                                 100,
                                 300 };
const setting<int> graph_channel{
  "plugins/darkroom/atrous", "gui_channel", N_ ("channel"), 0, 0, 2
};
using s = atrous_settings;
using curve = atrous_curve s::*;
struct channel
{
  const char *label, *tip;
  curve upper, lower;
  double r, g, b, a;
};
constexpr std::array channels{
  channel{ N_ ("luma"), N_ ("change lightness at each feature size"), &s::luma,
           &s::luma_noise, .6, .6, .6, .3 },
  channel{ N_ ("chroma"), N_ ("change color saturation at each feature size"),
           &s::chroma, &s::chroma_noise, .4, .2, 0, .4 },
  channel{ N_ ("edges"),
           N_ ("change edge halos at each feature size\nonly changes results "
               "of luma and chroma tabs"),
           &s::edges, nullptr, .1, .2, .3, .4 }
};

struct plot
{
  double w, h;
  explicit plot (GtkWidget *area)
      : w (std::max (1, gtk_widget_get_width (area) - 2 * inset)),
        h (std::max (1, gtk_widget_get_height (area) - 2 * inset - handle))
  {
  }
  float
  x (pointer_sample p) const
  {
    return std::clamp ((p.x - inset) / w, 0., 1.);
  }
  float
  y (pointer_sample p) const
  {
    return 1 - std::clamp ((p.y - inset) / h, 0., 1.);
  }

  void
  trace (cairo_t *cr, const atrous_curve &line, bool reverse = false) const
  {
    for (int i = 0; i < 64; ++i)
      {
        const float t = float (reverse ? 63 - i : i) / 63;
        cairo_line_to (cr, w * t, h * (1 - line (t)));
      }
  }

  void
  labels (GtkWidget *area, cairo_t *cr, curve active) const
  {
    g_autoptr (PangoLayout) layout
        = gtk_widget_create_pango_layout (area, nullptr);
    g_autoptr (PangoFontDescription) font
        = pango_font_description_copy (pango_context_get_font_description (
            pango_layout_get_context (layout)));
    pango_font_description_set_weight (font, PANGO_WEIGHT_BOLD);
    pango_font_description_set_absolute_size (font, .06 * h * PANGO_SCALE);
    pango_layout_set_font_description (layout, font);
    cairo_set_source_rgb (cr, background, background, background);
    const auto label = [&] (const char *text, double x, double y)
      {
        pango_layout_set_text (layout, text, -1);
        PangoRectangle ink;
        pango_layout_get_pixel_extents (layout, &ink, nullptr);
        cairo_save (cr);
        if (x != .5)
          {
            cairo_move_to (cr, x * w - (x < .5 ? ink.y : ink.height),
                           y * h + ink.width);
            cairo_rotate (cr, -.5 * std::numbers::pi);
          }
        else
          cairo_move_to (cr, .5 * (w - ink.width), y * h - ink.height);
        pango_cairo_show_layout (cr, layout);
        cairo_restore (cr);
      };
    const bool noise = active == &s::luma_noise || active == &s::chroma_noise;
    label (C_ ("graph", "coarse"), .02, .14);
    label (_ ("fine"), .98, .14);
    label (noise                 ? _ ("smooth")
           : active == &s::edges ? _ ("bold")
                                 : _ ("contrasty"),
           .5, .08);
    label (noise                 ? _ ("noisy")
           : active == &s::edges ? _ ("dull")
                                 : _ ("smooth"),
           .5, .98);
  }
};

struct graph
{
  panel_context context;
  instance_id id;
  GtkWidget *area = nullptr;
  GtkNotebook *tabs = GTK_NOTEBOOK (gtk_notebook_new ());
  gtk::connection switched{};
  int height = context.preferences ? context.preferences->get (graph_height)
                                   : graph_height.initial;
  int page = context.preferences ? context.preferences->get (graph_channel)
                                 : graph_channel.initial;
  curve active = channels[page].upper;
  s start{};
  std::optional<gesture> editing{};
  std::optional<int> resizing{}, selected{};
  bool hover = false, handle_hover = false;
  float x = 0, pick = 0, radius = 1.f / 6;

  int
  nearest (const atrous_curve &line) const
  {
    return int (std::ranges::min_element (line.x, {}, [this] (float v)
                                            { return std::abs (x - v); })
                - line.x.begin ());
  }

  void
  refresh () const
  {
    if (const auto current = context.find<s> (id))
      {
        const auto &line = *current.*active;
        gtk_accessible_update_property (GTK_ACCESSIBLE (area),
                                        GTK_ACCESSIBLE_PROPERTY_VALUE_NOW,
                                        double (line.y[nearest (line)]), -1);
        gtk_widget_queue_draw (area);
      }
  }

  void
  resize (int value, bool persist)
  {
    height = std::clamp (value, graph_height.minimum, graph_height.maximum);
    gtk_drawing_area_set_content_height (GTK_DRAWING_AREA (area), height);
    if (persist && context.preferences)
      context.preferences->set (graph_height, height);
  }

  void
  switch_to (int index)
  {
    if (!context.find (id))
      return;
    page = index;
    active = channels[page].upper;
    if (context.preferences)
      context.preferences->set (graph_channel, page);
    refresh ();
  }

  void
  leave ()
  {
    hover = handle_hover = false;
    selected.reset ();
    gtk_widget_set_cursor_from_name (area, nullptr);
    refresh ();
  }

  void
  motion (pointer_sample p)
  {
    const auto current = context.find<s> (id);
    if (!current)
      return;
    const plot box (area);
    const auto &ch = channels[page];
    const auto &top = *current.*ch.upper;
    x = box.x (p);
    handle_hover = p.y >= gtk_widget_get_height (area) - handle;
    hover = !handle_hover && box.y (p) > 0;
    const int k = nearest (top);
    if (p.y > box.h)
      selected = k;
    else
      {
        selected.reset ();
        active = ch.lower
                         && std::abs (box.y (p) - (*current.*ch.lower).y[k])
                                <= std::abs (box.y (p) - top.y[k])
                     ? ch.lower
                     : ch.upper;
      }
    gtk_widget_set_cursor_from_name (area,
                                     handle_hover ? "ns-resize" : nullptr);
    refresh ();
  }

  void
  replace (const s &next)
  {
    if (context.find (id))
      context.actions.send (context.editor.id (),
                            replace_settings{ id, next, editing });
  }

  void
  reset (pointer_sample p)
  {
    motion (p);
    if (handle_hover)
      return;
    if (auto current = context.find<s> (id))
      {
        *current.*active = s{}.*active;
        replace (*current);
      }
  }

  void
  move (s &p, int i, float position) const
  {
    if (i == 0 || i == 5)
      return;
    const auto &ch = channels[page];
    auto &knots = (p.*ch.upper).x;
    float low = knots[i - 1], high = knots[i + 1];
    // resetting one curve can leave the two sets of knots out of sync
    if (ch.lower)
      {
        const auto &other = (p.*ch.lower).x;
        low = std::max (low, other[i - 1]);
        high = std::min (high, other[i + 1]);
      }
    low += .001f;
    high -= .001f;
    if (low > high)
      return;
    knots[i] = std::clamp (position, low, high);
    if (ch.lower)
      (p.*ch.lower).x[i] = knots[i];
  }

  bool
  key (guint key, GdkModifierType mods)
  {
    if (editing || resizing || (mods & ~(GDK_SHIFT_MASK | GDK_CONTROL_MASK)))
      return false;
    auto current = context.find<s> (id);
    if (!current)
      return false;
    const auto &ch = channels[page];
    auto &top = *current.*ch.upper;
    int i = nearest (top);
    active = (mods & GDK_SHIFT_MASK) && ch.lower ? ch.lower : ch.upper;
    switch (key)
      {
      case GDK_KEY_Page_Up:
      case GDK_KEY_Page_Down:
        i = (i + (key == GDK_KEY_Page_Up ? 1 : 5)) % 6;
        break;
      case GDK_KEY_Home:
        top.y[i] = .5f;
        if (ch.lower)
          (*current.*ch.lower).y[i] = 0;
        break;
      case GDK_KEY_Left:
      case GDK_KEY_Right:
      case GDK_KEY_Up:
      case GDK_KEY_Down:
        {
          const float step
              = key == GDK_KEY_Up || key == GDK_KEY_Right ? .01f : -.01f;
          if (key == GDK_KEY_Left || key == GDK_KEY_Right
              || (mods & GDK_CONTROL_MASK))
            {
              if (i > 0 && i < 5)
                move (*current, i,
                      top.x[i] + step * (top.x[i + 1] - top.x[i - 1] - .002f));
            }
          else
            {
              auto &line = *current.*active;
              line = line.brushed (line.x[i], line.y[i] + step, radius);
            }
          break;
        }
      default:
        return false;
      }
    x = top.x[i];
    selected = i;
    hover = true;
    refresh ();
    if (key != GDK_KEY_Page_Up && key != GDK_KEY_Page_Down)
      replace (*current);
    return true;
  }

  void
  drag (drag_phase phase, pointer_sample p)
  {
    const plot box (area);
    if (phase == drag_phase::begin)
      {
        auto current = context.find<s> (id);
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
        pick = (start.*active) (x)-box.y (p);
        editing = context.actions.begin (context.editor.id (), id);
      }
    else if (phase == drag_phase::update)
      {
        if (resizing)
          resize (std::lround (p.y + .5 * handle), false);
        else if (editing)
          {
            auto next = start;
            if (!selected)
              next.*active
                  = (start.*active).brushed (x, box.y (p) + pick, radius);
            else
              move (next, *selected, box.x (p));
            replace (next);
          }
      }
    else
      {
        const bool cancel = phase == drag_phase::cancel;
        if (const auto saved = std::exchange (resizing, {}))
          resize (cancel ? *saved : height, !cancel);
        if (const auto token = std::exchange (editing, {}))
          context.actions.send (context.editor.id (),
                                end_drag{ *token, cancel });
        if (p.x < 0 || p.y < 0 || p.x >= gtk_widget_get_width (area)
            || p.y >= gtk_widget_get_height (area))
          leave ();
        else
          motion (p);
      }
  }

  bool
  step_page (double delta)
  {
    if (delta == 0 || !context.find (id))
      return false;
    gtk_notebook_set_current_page (tabs,
                                   std::clamp (page + int (delta), 0, 2));
    return true;
  }

  bool
  scroll (pointer_sample p, double dy)
  {
    if (dy == 0 || !context.find (id))
      return false;
    if (p.modifiers == (GDK_SHIFT_MASK | GDK_ALT_MASK))
      resize (height + int (dy), true);
    else if (p.modifiers == GDK_ALT_MASK)
      return step_page (dy);
    else
      radius = std::clamp (radius * (1.f - .1f * float (dy)), .25f / 6, 1.f);
    refresh ();
    return true;
  }

  void
  paint (const paint_context &ctx) const
  {
    const auto current = context.find<s> (id);
    if (!current)
      return;
    const plot box (area);
    const auto [w, h] = box;
    auto *cr = ctx.cr;
    cairo_set_source_rgb (cr, 119. / 255, 119. / 255, 119. / 255);
    cairo_paint (cr);
    if (hover || selected || handle_hover || resizing)
      {
        const double gray = handle_hover || resizing ? .65 : .4;
        cairo_set_source_rgb (cr, gray, gray, gray);
        cairo_set_line_width (cr, .5 * handle);
        cairo_move_to (cr, ctx.width * .375, ctx.height - .75 * handle);
        cairo_line_to (cr, ctx.width * .625, ctx.height - .75 * handle);
        cairo_stroke (cr);
      }
    cairo_translate (cr, inset, inset);
    cairo_set_source_rgb (cr, background, background, background);
    cairo_rectangle (cr, 0, 0, w, h);
    cairo_set_line_width (cr, .4);
    for (int k = 1; k < 8; ++k)
      {
        cairo_move_to (cr, k * w / 8, 0);
        cairo_line_to (cr, k * w / 8, h);
        cairo_move_to (cr, 0, k * h / 8);
        cairo_line_to (cr, w, k * h / 8);
      }
    cairo_stroke (cr);
    if (context.original && context.find (id)->enabled)
      {
        auto frame = photo_frame (*context.original);
        frame.bounds
            = edit_projection (*context.editor.current (), id, frame).bounds;
        const auto bands = atrous_scales (frame);
        cairo_set_source_rgba (cr, background, background, background, .3);
        for (std::size_t k = 0; k < bands.size (); k += 2)
          {
            const auto left = k + 1 == bands.size () ? 0 : bands[k + 1];
            cairo_rectangle (cr, left * w, 0, (bands[k] - left) * w, h);
          }
        cairo_fill (cr);
      }
    const auto p = hover || editing || selected ? *current : current->mixed ();
    cairo_set_line_width (cr, 2);
    for (int i = 1; i <= 3; ++i)
      {
        const auto &ch = channels[(page + i) % 3];
        cairo_set_source_rgba (cr, ch.r, ch.g, ch.b, ch.a * (i == 3 ? 1 : .5));
        if (ch.lower)
          box.trace (cr, p.*ch.lower, true);
        else
          cairo_move_to (cr, 0, h);
        box.trace (cr, p.*ch.upper);
        if (!ch.lower)
          cairo_line_to (cr, w, h);
        cairo_close_path (cr);
        cairo_stroke_preserve (cr);
        cairo_fill (cr);
      }
    if (hover || editing)
      {
        const auto &line = p.*active;
        cairo_save (cr);
        const double gray = active == channels[page].upper ? .7 : .1;
        cairo_set_source_rgb (cr, gray, gray, gray);
        cairo_set_line_width (cr, 1);
        for (int k = 0; k < 6; ++k)
          {
            cairo_arc (cr, w * line.x[k], h * (1 - line.y[k]), 3, 0,
                       2 * std::numbers::pi);
            if (selected == k)
              cairo_fill (cr);
            else
              cairo_stroke (cr);
          }
        cairo_restore (cr);
        box.trace (cr, line.brushed (x, 1, radius));
        box.trace (cr, line.brushed (x, 0, radius), true);
        cairo_close_path (cr);
        cairo_fill (cr);
        cairo_set_source_rgba (cr, .9, .9, .9, .5);
        cairo_arc (cr, x * w, h * (1 - line (x)), radius * w, 0,
                   2 * std::numbers::pi);
        cairo_stroke (cr);
        box.labels (area, cr, active);
      }
    cairo_set_line_width (cr, 1);
    cairo_set_source_rgb (cr, .6, .6, .6);
    for (int i = 1; i < 5; ++i)
      {
        const double pos = (*current.*channels[page].upper).x[i] * w;
        cairo_move_to (cr, pos - 3.5, h + 4);
        cairo_line_to (cr, pos, h - 3);
        cairo_line_to (cr, pos + 3.5, h + 4);
        cairo_close_path (cr);
        if (selected == i)
          cairo_fill (cr);
        else
          cairo_stroke (cr);
      }
  }
};
}

panel_content
atrous_panel (const panel_context &context, instance_id id)
{
  auto fields = field_panel (context, id);
  const auto state = std::make_shared<graph> (graph{ context, id });
  auto *tabs = state->tabs;
  gtk_widget_add_css_class (GTK_WIDGET (tabs), "selection-actions");
  for (const auto &ch : channels)
    {
      auto *tab = gtk_label_new (_ (ch.label));
      gtk_widget_set_tooltip_text (tab, _ (ch.tip));
      auto *child = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
      gtk_notebook_append_page (tabs, child, tab);
      g_object_set (gtk_notebook_get_page (tabs, child), "tab-expand", true,
                    "tab-fill", true, nullptr);
    }
  gtk_notebook_set_current_page (tabs, state->page);
  auto *area = drawing_area (
      _ ("contrast equalizer graph"), 0, state->height,
      [state] (const paint_context &c) { state->paint (c); },
      GTK_ACCESSIBLE_ROLE_SLIDER);
  state->area = area;
  gtk_widget_set_margin_start (area, 10);
  gtk_widget_set_margin_end (area, 10);
  gtk_widget_set_focusable (area, true);
  gtk_accessible_update_property (GTK_ACCESSIBLE (area),
                                  GTK_ACCESSIBLE_PROPERTY_VALUE_MIN, 0.,
                                  GTK_ACCESSIBLE_PROPERTY_VALUE_MAX, 1., -1);
  state->refresh ();
  gtk_widget_set_tooltip_text (area, _ ("shift+alt+scroll to change height"));
  gtk_box_prepend (GTK_BOX (fields.widget), area);
  gtk_box_prepend (GTK_BOX (fields.widget), GTK_WIDGET (tabs));
  state->switched = gtk::connect (
      tabs, "switch-page",
      [g = state.get ()] (GtkNotebook *, GtkWidget *, guint page)
        { g->switch_to (page); });
  bind_input (GTK_WIDGET (tabs),
              { .scroll =
                    [state] (auto, double dx, double dy)
                  {
                    return state->step_page (
                        std::abs (dx) > std::abs (dy) ? dx : dy);
                  },
                .discrete = true });
  bind_input (
      area, { .drag = [state] (auto phase, auto p) { state->drag (phase, p); },
              .motion = [state] (auto p) { state->motion (p); },
              .leave = [state] { state->leave (); },
              .scroll = [state] (auto p, double, double dy)
                { return state->scroll (p, dy); },
              .key = [state] (auto key, auto mods)
                { return state->key (key, mods); },
              .double_click = [state] (auto p) { state->reset (p); },
              .discrete = true });
  fields.unbind = [state, unbind = std::move (fields.unbind)]
    {
      state->switched = {};
      unbind_input (GTK_WIDGET (state->tabs));
      unbind_input (state->area);
      gtk_drawing_area_set_draw_func (GTK_DRAWING_AREA (state->area), nullptr,
                                      nullptr, nullptr);
      unbind ();
    };
  fields.refresh
      = [state, refresh = std::move (fields.refresh)] (const instance &item)
    {
      refresh (item);
      state->refresh ();
    };
  return fields;
}
}
