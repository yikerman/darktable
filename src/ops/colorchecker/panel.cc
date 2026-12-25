/*
    This file is part of darktable,
    Copyright (C) 2016-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/analysis.h"
#include "session/chart/calibration.h"
#include "settings.h"
#include "ui/dtgtk/paint.hpp"
#include "ui/gui/desktop/dialogs.h"
#include "ui/panels/operation_gui.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <glib/gi18n.h>
#include <utility>

namespace dt::ops
{
namespace
{
using chart::lab;
using chart::patch;

double
_chroma (const lab &v)
{
  return std::hypot (double (v[1]), v[2]);
}

double
_distance (const lab &a, const lab &b)
{
  return std::hypot (double (a[0]) - b[0], double (a[1]) - b[1],
                     double (a[2]) - b[2]);
}

struct checker : std::enable_shared_from_this<checker>
{
  panel_context context;
  instance_id id;
  GtkWidget *grid, *pick, *add, *load;
  GtkDropDown *choice;
  GtkGesture *click;
  GtkLabel *status;
  GtkBox *controls;
  GtkWidget *sliders[4]{};
  std::vector<patch> patches;
  std::vector<chart::difference> colors;
  std::optional<lab> sample;
  std::optional<gesture> active;
  std::size_t selected = 0, epoch = 0;
  bool absolute = false, updating = false, attached = true;
  patch initial;

  checker (const panel_context &context, instance_id id)
      : context (context), id (id)
  {
  }

  int
  columns () const
  {
    return patches.size () > 24 ? 7 : 6;
  }
  int
  rows () const
  {
    return patches.size () > 24 ? 7 : 4;
  }

  std::optional<std::size_t>
  hit (double x, double y) const
  {
    const int w = gtk_widget_get_width (grid),
              h = gtk_widget_get_height (grid);
    if (x < 0 || x >= w || y < 0 || y >= h)
      return {};
    return int (x * columns () / w) + columns () * int (y * rows () / h);
  }

  void
  paint (const paint_context &ctx) const
  {
    const double w = double (ctx.width) / columns (),
                 h = double (ctx.height) / rows ();
    auto *cr = ctx.cr;
    for (std::size_t i = 0; i < patches.size (); ++i)
      {
        const auto &rgb = colors[i].rgb;
        const auto &item = patches[i];
        const double x = i % columns () * w, y = i / columns () * h;
        cairo_set_source_rgb (cr, rgb[0], rgb[1], rgb[2]);
        cairo_rectangle (cr, x, y, w - 1, h - 1);
        cairo_fill (cr);
        const auto outline = [&] (double offset, double value)
          {
            cairo_set_source_rgb (cr, value, value, value);
            cairo_rectangle (cr, x + offset, y + offset, w - 1 - 2 * offset,
                             h - 1 - 2 * offset);
            cairo_stroke (cr);
          };
        if (item.reference != item.source)
          {
            cairo_set_line_width (cr, 1);
            outline (1, 0);
            outline (2, 1);
          }
        if (i == selected)
          {
            cairo_set_line_width (cr, 2);
            outline (5, item.source[0] > 80 ? 0 : 1);
          }
      }
  }

  const operation_values *
  current () const
  {
    return context.find<operation_values> (id);
  }

  bool
  commit (const std::vector<patch> &next)
  {
    const auto *now = current ();
    if (!now)
      return false;
    auto p = *now;
    p.fields.at ("patches") = checker_values (next);
    if (!valid_operation (p))
      return false;
    return context.actions.send (context.editor.id (),
                                 replace_settings{ id, std::move (p), active })
           != action_result::rejected;
  }

  void
  finish (bool cancel)
  {
    if (auto token = std::exchange (active, {}))
      context.actions.send (context.editor.id (), end_drag{ *token, cancel });
  }

  void
  drag (int component, drag_phase phase, double value)
  {
    if (!attached || patches.empty ())
      return;
    if (phase == drag_phase::begin)
      {
        active = context.actions.begin (context.editor.id (), id);
        initial = patches[selected];
      }
    else if (phase == drag_phase::update && active)
      {
        auto next = patches;
        auto &target = next[selected].reference;
        const auto &src = initial.source;
        if (component == 0)
          target[0] = value + (absolute ? 0 : src[0]);
        else if (component < 3)
          target[component] = std::clamp (
              value + (absolute ? 0 : src[component]), -128., 128.);
        else
          {
            const double c = std::clamp (
                value + (absolute ? 0 : _chroma (src)), .01, 128.);
            const double scale
                = c / std::max (1e-4, _chroma (initial.reference));
            for (int j : { 1, 2 })
              target[j]
                  = std::clamp (initial.reference[j] * scale, -128., 128.);
          }
        if (const auto *kept = commit (next) ? nullptr : current ())
          refresh (*kept);
      }
    else
      finish (phase == drag_phase::cancel);
  }

  void
  display ()
  {
    updating = true;
    gtk_drop_down_set_selected (choice, patches.empty ()
                                            ? GTK_INVALID_LIST_POSITION
                                            : guint (selected));
    gtk_widget_set_sensitive (GTK_WIDGET (controls), !patches.empty ());
    gtk_widget_set_sensitive (add, sample && patches.size () < checker_limit);
    gtk_widget_queue_draw (grid);
    updating = false;
    const auto p = patches.empty () ? patch{} : patches[selected];
    const auto &v = p.reference;
    const auto src = absolute ? lab{} : p.source;
    const double values[]{ double (v[0]) - src[0], double (v[1]) - src[1],
                           double (v[2]) - src[2],
                           _chroma (v) - _chroma (src) };
    const char *labels[]{ _ ("lightness"), _ ("green-magenta offset"),
                          _ ("blue-yellow offset"), _ ("saturation") };
    const double low[]{ -100, -256, -256, -128 }, high[]{ 200, 256, 256, 128 };
    for (int i = 0; i < 4; ++i)
      {
        auto *&slider = sliders[i];
        if (slider)
          {
            // HDR chart targets may lie outside the usual track (e.g. Fuji
            // Provia white)
            auto *range
                = gtk_spin_button_get_adjustment (bauhaus::entry (slider));
            if (values[i] >= gtk_adjustment_get_lower (range)
                && values[i] <= gtk_adjustment_get_upper (range))
              {
                bauhaus::set_value (slider, values[i]);
                continue;
              }
            bauhaus::set_change (slider, {});
            gtk_box_remove (controls, slider);
          }
        const bauhaus::limits bounds{ std::min (low[i], values[i]),
                                      std::max (high[i], values[i]),
                                      .01,
                                      0,
                                      2,
                                      low[i],
                                      high[i] };
        slider = bauhaus::slider (
            labels[i], bounds, values[i],
            [owner = shared_from_this (), i] (auto phase, double v)
              { owner->drag (i, phase, v); });
        if (i == 1)
          bauhaus::set_gradient (slider, { { 0, { 0, 1, .2f, 1 } },
                                           { .5, { 1, 1, 1, 1 } },
                                           { 1, { 1, 0, .2f, 1 } } });
        if (i == 2)
          bauhaus::set_gradient (slider, { { 0, { 0, 0, 1, 1 } },
                                           { .5, { 1, 1, 1, 1 } },
                                           { 1, { 1, 1, 0, 1 } } });
        gtk_box_insert_child_after (controls, slider,
                                    i ? sliders[i - 1] : nullptr);
      }
  }

  void
  refresh (const operation_values &params)
  {
    ++epoch;
    sample.reset ();
    gtk_label_set_text (status, "");
    auto next = checker_patches (params);
    if (!std::ranges::equal (next, patches, {}, &patch::source,
                             &patch::source))
      {
        colors = next.empty () ? std::vector<chart::difference>{}
                               : chart::differences ({ "", "", next });
        updating = true;
        auto *strings = gtk_string_list_new (nullptr);
        for (const auto &p : next)
          {
            auto text = std::string (_ ("patch #")) + p.name;
            gtk_string_list_append (strings, text.c_str ());
          }
        gtk_drop_down_set_model (choice, G_LIST_MODEL (strings));
        g_object_unref (strings);
        gtk_widget_set_size_request (grid, 128, next.size () > 24 ? 184 : 128);
        updating = false;
      }
    patches = std::move (next);
    selected = patches.empty () ? 0 : std::min (selected, patches.size () - 1);
    display ();
  }

  void
  select (std::size_t index)
  {
    if (active || index >= patches.size ())
      return;
    selected = index;
    ++epoch;
    sample.reset ();
    gtk_label_set_text (status, "");
    display ();
  }

  void
  use_sample (std::size_t index)
  {
    if (!sample || active)
      return;
    auto next = patches;
    if (index >= next.size ())
      {
        if (next.size () == checker_limit)
          return;
        index = next.size ();
        next.emplace_back ();
      }
    for (std::size_t i = 0; i < next.size (); ++i)
      if (i != index && _distance (next[i].source, *sample) < .001)
        {
          gtk_label_set_text (status, _ ("this color already has a patch"));
          return;
        }
    next[index].source = next[index].reference = *sample;
    if (commit (next))
      select (index);
  }

  void
  remove (std::size_t index)
  {
    auto next = patches;
    next.erase (next.begin () + index);
    const auto current = selected;
    if (commit (next) && current > index)
      select (current - 1);
  }

  void
  press (GtkGestureSingle *gesture, int count, double x, double y)
  {
    const auto i = hit (x, y);
    if (!i || active)
      return;
    auto button = gtk_gesture_single_get_current_button (gesture);
    auto mods = gtk_event_controller_get_current_event_state (
        GTK_EVENT_CONTROLLER (gesture));
    if (button == GDK_BUTTON_PRIMARY && (mods & GDK_SHIFT_MASK) && sample)
      use_sample (*i);
    else if (*i < patches.size ())
      {
        if (button == GDK_BUTTON_SECONDARY)
          remove (*i);
        else if (button == GDK_BUTTON_PRIMARY)
          {
            select (*i);
            if (count == 2)
              {
                auto next = patches;
                next[*i].reference = next[*i].source;
                commit (next);
              }
          }
      }
  }

  void
  request ()
  {
    const auto ticket = ++epoch;
    sample.reset ();
    gtk_label_set_text (status,
                        _ ("pick a color or drag over an area in the image"));
    display ();
    context.pick_area (
        id, measurement_space::lab,
        [weak = weak_from_this (), ticket] (const picker_values &result)
          {
            auto s = weak.lock ();
            if (!s || !s->attached || s->epoch != ticket)
              return;
            ++s->epoch;
            s->sample = result.mean;
            auto nearest = std::ranges::min_element (
                s->patches, {}, [&] (const patch &p)
                  { return _distance (p.source, result.mean); });
            s->selected = nearest - s->patches.begin ();
            gtk_label_set_text (
                s->status,
                _ ("shift-click to replace a patch or add this sample"));
            s->display ();
          });
  }

  void
  open ()
  {
    const auto ticket = ++epoch;
    choose_files (load, file_choice::open, _ ("load chart calibration"),
                  [weak = weak_from_this (), ticket] (file_reply reply)
                    {
                      auto s = weak.lock ();
                      if (!s || !s->attached || s->epoch != ticket)
                        return;
                      gtk_label_set_text (s->status, reply.error.c_str ());
                      if (reply.paths.empty ())
                        return;
                      try
                        {
                          std::ifstream stream (reply.paths.front ());
                          auto chart = chart::read_csv (stream);
                          if (chart.patches.size () > checker_limit)
                            throw std::invalid_argument (
                                _ ("fit this chart to at most 49 patches in "
                                   "darktable-chart"));
                          chart::checker_table (chart.patches);
                          if (!s->commit (chart.patches))
                            throw std::invalid_argument (
                                _ ("could not apply chart calibration"));
                          s->select (0);
                          if (!chart.tone.empty ())
                            gtk_label_set_text (
                                s->status,
                                _ ("load the same calibration in tone curve "
                                   "after this operation"));
                        }
                      catch (const std::exception &e)
                        {
                          gtk_label_set_text (s->status, e.what ());
                        }
                    });
  }

  void
  unbind ()
  {
    attached = false;
    cancel_dialog (load);
    finish (true);
    unbind_input (grid);
    for (auto *w : { pick, add, load, GTK_WIDGET (choice) })
      g_signal_handlers_disconnect_by_data (w, this);
    g_signal_handlers_disconnect_by_data (click, this);
    for (auto *slider : sliders)
      bauhaus::set_change (slider, {});
  }
};
}

panel_content
colorchecker_panel (const panel_context &context, instance_id id)
{
  auto panel = field_panel (context, id);
  auto s = std::make_shared<checker> (context, id);
  auto *box = GTK_BOX (panel.widget);
  s->load = gtk_button_new_with_label (_ ("load chart calibration"));
  gtk_box_append (box, s->load);
  g_signal_connect (s->load, "clicked",
                    G_CALLBACK (+[] (GtkButton *, checker *s) { s->open (); }),
                    s.get ());

  s->grid = drawing_area (_ ("color patches"), 128, 128,
                          [s] (const paint_context &ctx) { s->paint (ctx); });
  gtk_box_append (box, s->grid);
  s->click = gtk_gesture_click_new ();
  gtk_gesture_single_set_button (GTK_GESTURE_SINGLE (s->click), 0);
  g_signal_connect (
      s->click, "pressed",
      G_CALLBACK (+[] (GtkGestureSingle *g, int n, double x, double y,
                       checker *s) { s->press (g, n, x, y); }),
      s.get ());
  gtk_widget_add_controller (s->grid, GTK_EVENT_CONTROLLER (s->click));
  bind_input (s->grid,
              { .motion = [s] (pointer_sample p)
                  {
                    const auto index = s->hit (p.x, p.y);
                    if (!index || *index >= s->patches.size ())
                      {
                        gtk_widget_set_tooltip_text (s->grid, nullptr);
                        return;
                      }
                    const auto &v = s->patches[*index].source;
                    auto *message = g_strdup_printf (
                        _ ("(%.2f %.2f %.2f)\noutlined patches are "
                           "modified\nclick to select, "
                           "double-click to reset, right-click to delete"),
                        v[0], v[1], v[2]);
                    gtk_widget_set_tooltip_text (s->grid, message);
                    g_free (message);
                  } });
  auto *row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4);
  s->choice = GTK_DROP_DOWN (gtk_drop_down_new (nullptr, nullptr));
  gtk_accessible_update_property (GTK_ACCESSIBLE (s->choice),
                                  GTK_ACCESSIBLE_PROPERTY_LABEL, _ ("patch"),
                                  -1);
  gtk_widget_set_hexpand (GTK_WIDGET (s->choice), true);
  gtk_box_append (GTK_BOX (row), GTK_WIDGET (s->choice));
  gtk_box_append (box, row);
  g_signal_connect (s->choice, "notify::selected",
                    G_CALLBACK (+[] (GtkDropDown *d, GParamSpec *, checker *s)
                                  {
                                    if (!s->updating)
                                      s->select (
                                          gtk_drop_down_get_selected (d));
                                  }),
                    s.get ());
  s->pick = gtk_button_new_with_label (_ ("pick"));
  gtk_widget_set_sensitive (s->pick, bool (context.pick_area));
  if (context.pick_area)
    g_signal_connect (
        s->pick, "clicked",
        G_CALLBACK (+[] (GtkButton *, checker *s) { s->request (); }),
        s.get ());
  gtk_box_append (GTK_BOX (row), s->pick);
  s->add = gtk_button_new_with_label (_ ("add"));
  g_signal_connect (s->add, "clicked",
                    G_CALLBACK (+[] (GtkButton *, checker *s)
                                  { s->use_sample (checker_limit); }),
                    s.get ());
  gtk_box_append (GTK_BOX (row), s->add);

  auto *mode = bauhaus::chooser (
      _ ("target color"), { { 0, _ ("relative") }, { 1, _ ("absolute") } }, 0,
      [s] (int index)
        {
          if (!s->attached)
            return;
          s->absolute = index;
          ++s->epoch;
          s->sample.reset ();
          gtk_label_set_text (s->status, "");
          s->display ();
        });
  gtk_box_append (box, mode);
  s->controls = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 4));
  gtk_box_append (box, GTK_WIDGET (s->controls));
  s->status = GTK_LABEL (gtk_label_new (nullptr));
  gtk_label_set_wrap (s->status, true);
  gtk_box_append (box, GTK_WIDGET (s->status));
  s->refresh (present (s->current ()));
  panel.primary = GTK_WIDGET (s->choice);
  panel.unbind = [s, release = std::move (panel.unbind)]
    {
      s->unbind ();
      release ();
    };
  panel.refresh
      = [s, refresh = std::move (panel.refresh)] (const instance &item)
    {
      refresh (item);
      s->refresh (std::get<operation_values> (item.params));
    };
  return panel;
}
}
