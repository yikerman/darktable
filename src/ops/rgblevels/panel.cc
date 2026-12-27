/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/analysis.h"
#include "settings.h"
#include "ui/bauhaus/controls.h"
#include "ui/dtgtk/paint.hpp"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/settings.hpp"
#include "ui/panels/operation_gui.hpp"

#include <algorithm>
#include <cmath>
#include <glib/gi18n.h>

namespace dt::ops
{
namespace
{
constexpr int inset = 5, resize_handle = 6;
const setting<int> graph_height{ "plugins/darkroom/rgblevels",
                                 "graphheight",
                                 N_ ("rgb levels graph height"),
                                 200,
                                 100,
                                 300 };

struct levels_panel : std::enable_shared_from_this<levels_panel>
{
  levels_panel (panel_context c, instance_id id)
      : context (std::move (c)), id (id)
  {
  }

  panel_context context;
  instance_id id;
  GtkWidget *area = nullptr;
  GtkWidget *preserve = nullptr;
  GtkNotebook *tabs = nullptr;
  GtkToggleButton *region = nullptr;
  gtk::connections links{};
  int height = context.preferences ? context.preferences->get (graph_height)
                                   : graph_height.initial;
  bool bound = true, resetting = false, hovering = false;
  levels_mode mode = levels_mode::linked;
  unsigned channel = 0, selected = 0;
  std::optional<gesture> editing{};
  std::optional<int> resizing{};
  rgblevels_settings initial{};
  std::function<void ()> cancel_sample{};
  std::optional<scope_counts> histogram{};

  float
  position (double x) const
  {
    return std::clamp (
        float (x - inset)
            / std::max (1, gtk_widget_get_width (area) - 2 * inset),
        0.f, 1.f);
  }

  bool
  on_resize (double y) const
  {
    return y >= gtk_widget_get_height (area) - resize_handle;
  }

  void
  resize (int next, bool save)
  {
    height = std::clamp (next, graph_height.minimum, graph_height.maximum);
    gtk_drawing_area_set_content_height (GTK_DRAWING_AREA (area), height);
    if (save && context.preferences)
      context.preferences->set (graph_height, height);
  }

  void
  show_region (bool active)
  {
    resetting = true;
    gtk_toggle_button_set_active (region, active);
    resetting = false;
  }

  void
  stop_sample ()
  {
    if (auto cancel = std::exchange (cancel_sample, {}))
      cancel ();
    show_region (false);
  }

  void
  refresh (const instance &item)
  {
    const auto next = item.params.as<rgblevels_settings> ().mode;
    if (mode != next)
      {
        stop_sample ();
        mode = next;
        channel = 0;
        gtk_notebook_set_current_page (tabs, 0);
      }
    gtk_widget_set_visible (GTK_WIDGET (tabs),
                            mode == levels_mode::independent);
    gtk_widget_set_visible (preserve, mode == levels_mode::linked);
    gtk_widget_queue_draw (area);
  }

  void
  submit (const rgblevels_settings &p,
          activation enable = activation::on_change)
  {
    if (context.find (id))
      context.actions.send (
          context.editor.id (),
          replace_settings{
              .target = id, .params = p, .drag = editing, .enable = enable });
  }

  void
  motion (pointer_sample p)
  {
    const auto settings = context.find<rgblevels_settings> (id);
    if (!settings || editing)
      return;
    const bool on_handle = on_resize (p.y);
    hovering = !on_handle;
    const auto &points = settings->levels[channel];
    const auto x = position (p.x);
    selected
        = unsigned (std::ranges::min_element (points, {}, [x] (float v)
                                                { return std::abs (v - x); })
                    - points.begin ());
    gtk_widget_set_cursor_from_name (area, on_handle ? "ns-resize" : nullptr);
    gtk_widget_queue_draw (area);
  }

  void
  finish (bool cancel)
  {
    if (const auto previous = std::exchange (resizing, {}))
      resize (cancel ? *previous : height, !cancel);
    if (const auto token = std::exchange (editing, {}))
      context.actions.send (context.editor.id (), end_drag{ *token, cancel });
  }

  void
  drag (drag_phase phase, pointer_sample p)
  {
    if (phase == drag_phase::begin)
      {
        const auto settings = context.find<rgblevels_settings> (id);
        if (!settings)
          return;
        stop_sample ();
        motion (p);
        gtk_widget_grab_focus (area);
        if (on_resize (p.y))
          resizing = height;
        else
          {
            initial = *settings;
            editing = context.actions.begin (context.editor.id (), id);
          }
      }
    else if (phase == drag_phase::update)
      {
        if (resizing)
          resize (std::lround (p.y + .5 * resize_handle), false);
        else if (editing)
          {
            auto next = initial;
            next.levels[channel] = move_level (initial.levels[channel],
                                               selected, position (p.x));
            submit (next);
          }
      }
    else
      finish (phase == drag_phase::cancel);
  }

  bool
  nudge (float delta)
  {
    auto p = context.find<rgblevels_settings> (id);
    if (!p || editing)
      return false;
    stop_sample ();
    auto &points = p->levels[channel];
    points = move_level (points, selected, points[selected] + delta);
    submit (*p);
    return true;
  }

  void
  reset ()
  {
    if (auto settings = context.find<rgblevels_settings> (id))
      {
        stop_sample ();
        settings->levels[channel] = default_levels;
        submit (*settings);
      }
  }

  void
  sample (sample_extent extent, std::optional<unsigned> point = {})
  {
    stop_sample ();
    const auto settings = context.find<rgblevels_settings> (id);
    if (!context.sample || !settings)
      return;
    auto source = rgb_range_source (settings->preserve);
    if (settings->mode == levels_mode::independent)
      source = rgb_range_source (int (rgb_range_source::red) + int (channel));
    const measurement_request request{ point ? measurement_kind::picker
                                             : measurement_kind::range,
                                       measurement_space::working,
                                       {},
                                       id,
                                       true,
                                       source };
    show_region (extent == sample_extent::area);
    cancel_sample = context.sample (
        request, extent,
        [weak = weak_from_this (), original = context.editor.current (),
         picked = channel, point] (const observation *reading)
          {
            auto s = weak.lock ();
            if (!s || !s->bound)
              return;
            s->cancel_sample = {};
            s->show_region (false);
            if (!reading || s->context.editor.current () != original
                || s->channel != picked)
              return;
            auto settings = s->context.find<rgblevels_settings> (s->id);
            if (!settings)
              return;
            auto &points = settings->levels[picked];
            if (point)
              {
                // the point pickers in rgblevels.c:778 read the first RGB lane
                const auto value
                    = std::get<picker_values> (reading->values).mean[0];
                const auto adjusted = pick_level (points, *point, value);
                if (adjusted == points)
                  return;
                points = adjusted;
              }
            else
              {
                const auto &range = std::get<measured_range> (reading->values);
                if (!range.limits)
                  return;
                const auto adjusted = automatic_levels (range.limits->first,
                                                        range.limits->second);
                if (!adjusted)
                  return;
                points = *adjusted;
              }
            s->submit (*settings, activation::always);
          });
  }

  void
  plot (cairo_t *cr, int w, int h, bool linked)
  {
    if (!histogram)
      return;
    const auto first = linked ? 0 : channel;
    const auto end = linked ? 3 : channel + 1;
    std::uint32_t largest = 0;
    for (auto c = first; c < end; ++c)
      for (int bin = 0; bin < scope_counts::bins; ++bin)
        largest = std::max (largest, histogram->at (int (c), bin));
    if (largest == 0)
      return;

    constexpr std::array<GdkRGBA, 3> colors{
      { { 1, .25f, .25f, 1 }, { .25f, 1, .25f, 1 }, { .25f, .5f, 1, 1 } }
    };
    const auto max = std::log1p (double (largest));
    cairo_push_group (cr);
    cairo_set_operator (cr, CAIRO_OPERATOR_ADD);
    for (auto c = first; c < end; ++c)
      {
        cairo_move_to (cr, 0, h);
        for (int bin = 0; bin < scope_counts::bins; ++bin)
          {
            const auto y = std::log1p (double (histogram->at (int (c), bin)));
            cairo_line_to (cr, double (w) * bin / (scope_counts::bins - 1),
                           h - (h - inset) * y / max);
          }
        cairo_line_to (cr, w, h);
        cairo_close_path (cr);
        const auto &color = colors[c];
        cairo_set_source_rgb (cr, color.red, color.green, color.blue);
        cairo_fill (cr);
      }
    cairo_pop_group_to_source (cr);
    cairo_paint_with_alpha (cr, .2);
  }

  void
  paint (const paint_context &ctx)
  {
    const auto settings = context.find<rgblevels_settings> (id);
    if (!settings)
      return;
    auto *cr = ctx.cr;
    const auto w = std::max (1, ctx.width - 2 * inset);
    const auto h = std::max (1, ctx.height - 2 * inset - resize_handle);
    cairo_set_source_rgb (cr, .2, .2, .2);
    cairo_paint (cr);
    cairo_translate (cr, inset, inset);
    cairo_set_source_rgb (cr, .3, .3, .3);
    cairo_rectangle (cr, 0, 0, w, h);
    cairo_fill_preserve (cr);
    cairo_set_source_rgb (cr, .1, .1, .1);
    cairo_set_line_width (cr, 1);
    cairo_stroke (cr);
    for (int i = 1; i < 4; ++i)
      {
        cairo_move_to (cr, w * i / 4., 0);
        cairo_line_to (cr, w * i / 4., h);
      }
    cairo_set_line_width (cr, .4);
    cairo_stroke (cr);

    const auto *item = context.find (id);
    if (item->enabled)
      plot (cr, w, h, settings->mode == levels_mode::linked);
    const auto &points = settings->levels[channel];
    const bool focus = gtk_widget_has_focus (area);
    for (unsigned i = 0; i < points.size (); ++i)
      {
        const auto x = w * points[i];
        const bool chosen = (hovering || focus) && i == selected;
        const double light = chosen ? 1 : .7;
        cairo_set_source_rgb (cr, light, light, light);
        cairo_set_line_width (cr, 2);
        cairo_move_to (cr, x, h);
        cairo_line_to (cr, x, 0);
        cairo_stroke (cr);
        const double gray = .5 * i;
        cairo_set_source_rgb (cr, gray, gray, gray);
        cairo_set_line_width (cr, 1);
        cairo_move_to (cr, x - 3.5, h + inset - 1);
        cairo_line_to (cr, x, h + inset - 8);
        cairo_line_to (cr, x + 3.5, h + inset - 1);
        cairo_close_path (cr);
        if (chosen)
          cairo_fill (cr);
        else
          cairo_stroke (cr);
      }
    cairo_set_source_rgb (cr, .45, .45, .45);
    cairo_move_to (cr, w / 2. - 8, h + inset + 2);
    cairo_rel_line_to (cr, 16, 0);
    cairo_stroke (cr);
  }

  void
  unbind ()
  {
    bound = false;
    stop_sample ();
    finish (true);
    links.clear ();
    unbind_input (area);
    gtk_drawing_area_set_draw_func (GTK_DRAWING_AREA (area), nullptr, nullptr,
                                    nullptr);
  }
};
}

panel_content
rgblevels_panel (const panel_context &context, instance_id id)
{
  auto panel = field_panel (context, id);
  auto s = std::make_shared<levels_panel> (context, id);
  auto *box = GTK_BOX (panel.widget);
  auto *mode = field_control (panel, "mode");
  s->preserve = field_control (panel, "preserve_colors");

  s->tabs = GTK_NOTEBOOK (gtk_notebook_new ());
  gtk_notebook_set_show_border (s->tabs, false);
  constexpr std::array names{ N_ ("R"), N_ ("G"), N_ ("B") };
  constexpr std::array descriptions{ N_ ("levels for red channel"),
                                     N_ ("levels for green channel"),
                                     N_ ("levels for blue channel") };
  for (unsigned i = 0; i < names.size (); ++i)
    {
      auto *label = gtk_label_new (_ (names[i]));
      gtk_widget_set_hexpand (label, true);
      gtk_widget_set_tooltip_text (label, _ (descriptions[i]));
      gtk_notebook_append_page (
          s->tabs, gtk_box_new (GTK_ORIENTATION_VERTICAL, 0), label);
    }
  gtk_box_insert_child_after (box, GTK_WIDGET (s->tabs), mode);
  s->links.push_back (gtk::connect (
      s->tabs, "switch-page",
      [self = s.get ()] (GtkNotebook *, GtkWidget *, guint page)
        {
          if (self->channel != page && self->context.find (self->id))
            {
              self->stop_sample ();
              self->finish (true);
              self->channel = page;
              gtk_widget_queue_draw (self->area);
            }
        }));

  s->area = drawing_area (_ ("rgb levels histogram"), 0, s->height,
                          [s] (const paint_context &ctx) { s->paint (ctx); });
  gtk_widget_set_focusable (s->area, true);
  gtk_widget_set_tooltip_text (
      s->area, _ ("drag handles to set black, gray, and white points"));
  gtk_box_insert_child_after (box, s->area, GTK_WIDGET (s->tabs));
  bind_input (
      s->area,
      { .drag = [s] (auto phase, auto p) { s->drag (phase, p); },
        .motion = [s] (auto p) { s->motion (p); },
        .leave =
            [s]
          {
            s->hovering = false;
            gtk_widget_queue_draw (s->area);
          },
        .scroll =
            [s] (auto p, double, double dy)
          {
            if (dy == 0)
              return false;
            const auto mods
                = p.modifiers & gtk_accelerator_get_default_mod_mask ();
            if (mods == (GDK_SHIFT_MASK | GDK_ALT_MASK))
              {
                s->resize (s->height + int (dy), true);
                return true;
              }
            s->motion (p);
            const float scale = mods & GDK_SHIFT_MASK     ? 10.f
                                : mods & GDK_CONTROL_MASK ? .1f
                                                          : 1.f;
            return s->nudge (-.002f * float (dy) * scale);
          },
        .key =
            [s] (guint key, GdkModifierType)
          {
            if (key == GDK_KEY_Up || key == GDK_KEY_Down)
              {
                s->selected = (s->selected + (key == GDK_KEY_Up ? 1 : 2)) % 3;
                gtk_widget_queue_draw (s->area);
                return true;
              }
            if (key == GDK_KEY_Left || key == GDK_KEY_Right)
              return s->nudge (key == GDK_KEY_Left ? -.002f : .002f);
            return false;
          },
        .double_click =
            [s] (auto p)
          {
            if (!s->on_resize (p.y))
              s->reset ();
          },
        .discrete = true });

  auto *points = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_box_set_homogeneous (GTK_BOX (points), true);
  gtk_box_insert_child_after (box, points, s->area);
  constexpr std::array pickers{ N_ ("pick black point from image"),
                                N_ ("pick medium gray point from image"),
                                N_ ("pick white point from image") };
  constexpr std::array shades{ .05f, .5f, .95f };
  for (unsigned i = 0; i < pickers.size (); ++i)
    {
      auto *button = bauhaus::picker_button (_ (pickers[i]), shades[i]);
      gtk_widget_set_halign (button, GTK_ALIGN_CENTER);
      gtk_box_append (GTK_BOX (points), button);
      gtk_widget_set_sensitive (button, bool (context.sample));
      s->links.push_back (
          gtk::connect (button, "clicked", [self = s.get (), i]
                          { self->sample (sample_extent::point, i); }));
    }
  auto *automatic = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_box_set_homogeneous (GTK_BOX (automatic), true);
  gtk_box_insert_child_after (box, automatic, points);
  auto *auto_button = gtk_button_new_with_label (_ ("auto"));
  gtk_widget_set_tooltip_text (auto_button, _ ("apply auto levels"));
  gtk_box_append (GTK_BOX (automatic), auto_button);
  auto *region_button = gtk_toggle_button_new ();
  s->region = GTK_TOGGLE_BUTTON (region_button);
  gtk_button_set_icon_name (GTK_BUTTON (region_button),
                            "color-select-symbolic");
  gtk_widget_add_css_class (region_button, "flat");
  const auto *region_label
      = _ ("apply auto levels based on a region defined by the user");
  gtk_widget_set_tooltip_text (region_button, region_label);
  gtk_accessible_update_property (GTK_ACCESSIBLE (region_button),
                                  GTK_ACCESSIBLE_PROPERTY_LABEL, region_label,
                                  -1);
  gtk_box_append (GTK_BOX (automatic), region_button);

  for (auto *button : { auto_button, region_button })
    gtk_widget_set_sensitive (button, bool (context.sample));
  s->links.push_back (
      gtk::connect (auto_button, "clicked", [self = s.get ()]
                      { self->sample (sample_extent::whole); }));
  s->links.push_back (
      gtk::connect (region_button, "toggled",
                    [self = s.get ()]
                      {
                        if (self->resetting)
                          return;
                        if (gtk_toggle_button_get_active (self->region))
                          self->sample (sample_extent::area);
                        else
                          self->stop_sample ();
                      }));
  s->links.push_back (gtk::connect (panel.widget, "unmap", [self = s.get ()]
                                      { self->stop_sample (); }));

  s->refresh (present (context.find (id)));
  panel.primary = mode;
  panel.refresh
      = [s, refresh = std::move (panel.refresh)] (const instance &item)
    {
      refresh (item);
      s->refresh (item);
    };
  panel.unbind = [s, unbind = std::move (panel.unbind)]
    {
      s->unbind ();
      unbind ();
    };
  panel.reset = [s]
    {
      if (s->bound)
        s->stop_sample ();
    };
  panel.input_histogram
      = [weak = std::weak_ptr (s)] (const scope_counts *value)
    {
      if (const auto self = weak.lock (); self && self->bound)
        {
          self->histogram = value ? std::optional (*value) : std::nullopt;
          gtk_widget_queue_draw (self->area);
        }
    };
  return panel;
}
}
