/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/satcurvergb/measure.h"
#include "ops/satcurvergb/settings.h"
#include "ops/satcurvergb/tool.h"
#include "ui/dtgtk/paint.hpp"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/settings.hpp"
#include "ui/panels/operation_gui.hpp"

#include <cmath>
#include <glib/gi18n.h>
#include <utility>

namespace dt::ops
{
namespace
{
constexpr auto group = "plugins/darkroom/satcurve";
const setting<int> graph_height{
  group, "graph_height", N_ ("saturation curve"), 257, 180, 600
};
const setting<bool> expanded{ group, "expand_guided_filter",
                              N_ ("guided filter"), false };

struct graph
{
  double width, height;
  graph (int w, int h)
      : width (std::max (1, w - 10)), height (std::max (1, h - 20))
  {
  }
  knot
  position (pointer_sample p) const
  {
    return { std::clamp ((p.x - 5) / width, 0., 1.),
             std::clamp (1 - (p.y - 5) / height, 0., 1.) };
  }
  bool
  inside (pointer_sample p) const
  {
    return p.x >= 5 && p.x <= width + 5 && p.y >= 5 && p.y <= height + 5;
  }
};

void
_plot (cairo_t *cr, graph g, const curve_points &points, bool active,
       int selected)
{
  std::array<float, 256> values;
  sample_curve (points, interpolation::monotone_hermite, values);
  cairo_set_line_width (cr, active ? 2 : 1.2);
  for (int i = 0; i < 256; ++i)
    cairo_line_to (cr, i * g.width / 255, g.height * (1 - values[i]));
  cairo_stroke (cr);
  if (!active)
    return;
  cairo_set_line_width (cr, 1);
  for (int i = 0; i < int (points.size ()); ++i)
    {
      cairo_arc (cr, g.width * points[i].x, g.height * (1 - points[i].y),
                 i == selected ? 5 : 3, 0, 2 * G_PI);
      cairo_stroke (cr);
    }
}

struct controls : std::enable_shared_from_this<controls>
{
  panel_context context;
  instance_id id;
  GtkWidget *area = nullptr, *filter = nullptr, *sliders = nullptr;
  GtkToggleButton *mask = nullptr;
  GtkWidget *picker = nullptr;
  gtk::connections links{};
  std::shared_ptr<canvas_claim> claim{};
  std::function<void ()> cancel_pick{};
  std::optional<std::array<float, 3>> sample{};
  std::optional<scope_counts> histogram{};
  std::optional<gesture> drag{};
  std::optional<int> resize_start{};
  bool bound = true, brilliance = false;
  int selected = -1;
  controls (const panel_context &context, instance_id id)
      : context (context), id (id)
  {
  }

  graph
  geometry () const
  {
    return { gtk_widget_get_width (area), gtk_widget_get_height (area) };
  }
  bool
  handle (pointer_sample p) const
  {
    return p.y >= gtk_widget_get_height (area) - 5;
  }
  void
  resize (int h, bool save)
  {
    const int height
        = std::clamp (h, graph_height.minimum, graph_height.maximum);
    gtk_drawing_area_set_content_height (GTK_DRAWING_AREA (area), height);
    if (save && context.preferences)
      context.preferences->set (graph_height, height);
  }
  void
  update (const instance &item)
  {
    const auto p = item.params.as<satcurvergb_settings> ();
    gtk_check_button_set_active (GTK_CHECK_BUTTON (filter),
                                 p.use_guided_filter);
    gtk_widget_set_sensitive (filter, p.formula == saturation_formula::ucs);
    gtk_widget_set_sensitive (sliders, p.radius () != 0);
    if (!item.enabled)
      gtk_toggle_button_set_active (mask, false);
    if (!drag)
      selected = -1;
    gtk_widget_queue_draw (area);
  }

  void
  draw (const paint_context &ctx) const
  {
    if (!bound)
      return;
    const auto p = context.find<satcurvergb_settings> (id);
    if (!p)
      return;
    auto *cr = ctx.cr;
    const graph g (ctx.width, ctx.height);
    const double w = g.width, h = g.height;
    cairo_set_source_rgb (cr, .15, .15, .15);
    cairo_paint (cr);
    cairo_translate (cr, 5, 5);
    if (histogram)
      {
        std::uint32_t peak = 1;
        for (int i = 0; i < scope_counts::bins; ++i)
          peak = std::max (peak, histogram->at (0, i));
        cairo_set_source_rgba (cr, .8, .8, .8, .3);
        cairo_move_to (cr, 0, h);
        for (int i = 0; i < scope_counts::bins; ++i)
          cairo_line_to (
              cr, i * w / (scope_counts::bins - 1),
              h * (1 - std::log1p (histogram->at (0, i)) / std::log1p (peak)));
        cairo_line_to (cr, w, h);
        cairo_fill (cr);
      }
    if (sample)
      {
        const auto [mean, low, high] = *sample;
        cairo_set_source_rgba (cr, 1, 1, 1, .2);
        cairo_rectangle (cr, w * low, 0, std::max (1., w * (high - low)), h);
        cairo_fill (cr);
        cairo_set_source_rgb (cr, 1, 1, 1);
        cairo_set_line_width (cr, 1.2);
        cairo_move_to (cr, w * mean, 0);
        cairo_line_to (cr, w * mean, h);
        cairo_stroke (cr);
      }
    cairo_set_source_rgba (cr, 1, 1, 1, .08);
    cairo_set_line_width (cr, 1);
    for (int i = 0; i <= 4; ++i)
      {
        cairo_move_to (cr, 0, i * h / 4);
        cairo_line_to (cr, w, i * h / 4);
        cairo_move_to (cr, i * w / 4, 0);
        cairo_line_to (cr, i * w / 4, h);
      }
    cairo_stroke (cr);
    cairo_set_source_rgba (cr, .9, .9, .9, brilliance ? .5 : .95);
    _plot (cr, g, p->saturation, !brilliance, selected);
    cairo_set_source_rgba (cr, 1, .65, .2, brilliance ? .95 : .5);
    _plot (cr, g, p->brilliance, brilliance, selected);
    auto *gradient = cairo_pattern_create_linear (0, 0, w, 0);
    cairo_pattern_add_color_stop_rgb (gradient, 0, 1, 1, 1);
    cairo_pattern_add_color_stop_rgb (gradient, 1, .5, 0, .5);
    cairo_set_source (cr, gradient);
    cairo_pattern_destroy (gradient);
    cairo_rectangle (cr, 0, h + 2, w, 8);
    cairo_fill (cr);
  }

  void
  finish (bool cancel)
  {
    if (const auto start = std::exchange (resize_start, {}))
      resize (cancel ? *start
                     : gtk_drawing_area_get_content_height (
                           GTK_DRAWING_AREA (area)),
              !cancel);
    if (const auto token = std::exchange (drag, {}))
      context.actions.send (token->session, end_drag{ *token, cancel });
  }
  saturation_curve
  curve (satcurvergb_settings &p) const
  {
    return { brilliance ? p.brilliance : p.saturation };
  }
  void
  submit (const satcurvergb_settings &p)
  {
    context.actions.send (context.editor.id (),
                          replace_settings{ .target = id,
                                            .params = p,
                                            .drag = drag,
                                            .enable = activation::always });
  }
  void
  edit (drag_phase phase, pointer_sample point)
  {
    if (phase == drag_phase::end || phase == drag_phase::cancel)
      return finish (phase == drag_phase::cancel);
    auto p = context.find<satcurvergb_settings> (id);
    if (!p)
      return;
    auto tool = curve (*p);
    const auto at = geometry ().position (point);
    if (phase == drag_phase::begin)
      {
        gtk_widget_grab_focus (area);
        if (handle (point))
          {
            resize_start = gtk_widget_get_height (area);
            return;
          }
        selected = tool.nearest (at);
        const bool adding = selected < 0;
        if (adding)
          selected = tool.insert (at.x);
        if (selected < 0)
          return;
        drag = context.actions.begin (context.editor.id (), id);
        if (drag && adding)
          submit (*p);
        gtk_widget_queue_draw (area);
      }
    else if (resize_start)
      resize (int (point.y) + 2, false);
    else if (drag && selected >= 0 && selected < int (tool.points.size ()))
      {
        tool.move (selected, at);
        submit (*p);
      }
  }
  void
  motion (pointer_sample point)
  {
    if (drag || resize_start)
      return;
    auto p = context.find<satcurvergb_settings> (id);
    if (!p)
      return;
    gtk_widget_set_cursor_from_name (area,
                                     handle (point) ? "ns-resize" : nullptr);
    const auto g = geometry ();
    const int hit
        = g.inside (point) ? curve (*p).nearest (g.position (point)) : -1;
    if (hit != selected)
      {
        selected = hit;
        if (hit >= 0)
          gtk_widget_grab_focus (area);
        gtk_widget_queue_draw (area);
      }
  }
  bool
  scroll (pointer_sample point, double dy)
  {
    auto p = context.find<satcurvergb_settings> (id);
    if (!p || !dy)
      return false;
    if (point.modifiers == (GDK_SHIFT_MASK | GDK_ALT_MASK))
      {
        resize (gtk_widget_get_height (area) + int (dy), true);
        return true;
      }
    auto &points = curve (*p).points;
    if (selected < 0 || selected >= int (points.size ()))
      return false;
    auto &y = points[selected].y;
    y = std::clamp (y - dy * (point.modifiers == GDK_CONTROL_MASK ? .1 : .02),
                    0., 1.);
    const auto hit = selected;
    submit (*p);
    selected = hit;
    return true;
  }

  void
  remove (pointer_sample point, bool reset)
  {
    auto p = context.find<satcurvergb_settings> (id);
    if (!p || handle (point))
      return;
    auto tool = curve (*p);
    if (reset)
      tool.points = satcurvergb_settings{}.saturation;
    else
      {
        const int hit = tool.nearest (geometry ().position (point));
        if (hit < 0)
          return;
        tool.remove (hit, point.modifiers == GDK_CONTROL_MASK);
      }
    selected = -1;
    submit (*p);
  }

  void
  close ()
  {
    if (auto cancel = std::exchange (cancel_pick, {}))
      cancel ();
    sample.reset ();
    gtk_widget_queue_draw (area);
    gtk_toggle_button_set_active (mask, false);
    claim.reset ();
  }

  void
  preview ()
  {
    const auto *item = context.find (id);
    if (!item || !gtk_toggle_button_get_active (mask))
      {
        claim.reset ();
        return;
      }
    if (!item->enabled
        && context.actions.send (context.editor.id (), set_enabled{ id, true })
               == action_result::rejected)
      return close ();
    claim = context.take_canvas (
        { .view =
              [this] (render_options &o)
            {
              if (const auto *entry = context.find (id);
                  entry && entry->enabled)
                o.view
                    = view_of<satcurvergb_settings> (id, satcurvergb_view{});
            },
          .ended = [this] { gtk_toggle_button_set_active (mask, false); } });
    if (claim && claim->active ())
      claim->render ();
    else
      close ();
  }

  void
  pick ()
  {
    const bool active = bool (cancel_pick) || sample.has_value ();
    close ();
    if (active || !context.find (id))
      return;
    cancel_pick = context.sample (
        { measurement_kind::picker, measurement_space::working, {}, id, true },
        sample_extent::point,
        [weak = weak_from_this (),
         original = context.editor.current ()] (const observation *reading)
          {
            const auto self = weak.lock ();
            if (!self || !self->bound)
              return;
            self->cancel_pick = {};
            if (!reading || original != self->context.editor.current ())
              return;
            const auto p = self->context.find<satcurvergb_settings> (self->id);
            if (!p)
              return;
            self->sample
                = picked_saturation (std::get<picker_values> (reading->values),
                                     original->working, p->formula);
            for (auto &v : *self->sample)
              v = std::clamp (v, 0.f, 1.f);
            gtk_widget_queue_draw (self->area);
          });
  }
};
}

panel_content
satcurvergb_panel (const panel_context &context, instance_id id)
{
  auto panel = field_panel (context, id);
  auto *box = GTK_BOX (panel.widget);
  auto state = std::make_shared<controls> (context, id);
  auto *s = state.get ();
  auto *book = GTK_NOTEBOOK (gtk_notebook_new ());
  gtk_widget_add_css_class (GTK_WIDGET (book), "operation-tabs");
  gtk_notebook_set_show_border (book, false);
  gtk_box_append (box, GTK_WIDGET (book));
  for (const char *title : { _ ("saturation"), _ ("brilliance") })
    {
      auto *page = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
      gtk_notebook_append_page (book, page, gtk_label_new (title));
      g_object_set (gtk_notebook_get_page (book, page), "tab-expand", TRUE,
                    "tab-fill", TRUE, nullptr);
    }
  const int height = context.preferences
                         ? context.preferences->get (graph_height)
                         : graph_height.initial;
  s->area = drawing_area (_ ("saturation curve"), 0, height,
                          [state] (const paint_context &ctx)
                            { state->draw (ctx); });
  gtk_widget_set_focusable (s->area, true);
  gtk_box_append (box, s->area);
  s->links.push_back (
      gtk::connect (book, "switch-page",
                    [s] (GtkNotebook *, GtkWidget *, guint page)
                      {
                        s->finish (true);
                        s->selected = -1;
                        s->brilliance = page == 1;
                        gtk_widget_queue_draw (s->area);
                      }));
  bind_input (
      s->area,
      { .drag
        = [s] (drag_phase phase, pointer_sample p) { s->edit (phase, p); },
        .motion = [s] (pointer_sample p) { s->motion (p); },
        .secondary = [s] (pointer_sample p) { s->remove (p, false); },
        .scroll = [s] (pointer_sample p, double, double dy)
          { return s->scroll (p, dy); },
        .double_click = [s] (pointer_sample p) { s->remove (p, true); },
        .discrete = true });

  const auto move = [&] (GtkBox *target, const char *key)
    {
      auto *w = field_control (panel, key);
      auto hold = gtk::hold (w);
      gtk_box_remove (box, w);
      gtk_box_append (target, w);
      return w;
    };
  auto *row = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 5));
  gtk_box_append (box, GTK_WIDGET (row));
  s->picker = bauhaus::picker_button (_ ("pick saturation from image"));
  gtk_box_append (row, s->picker);
  gtk_widget_set_sensitive (s->picker, bool (context.sample));
  if (context.sample)
    s->links.push_back (
        gtk::connect (s->picker, "clicked", [s] { s->pick (); }));
  auto *mask = toggle_button (_ ("display saturation mask"),
                              [] (const paint_context &ctx)
                                {
                                  cairo_rectangle (ctx.cr, 0, 0, 16, 16);
                                  cairo_arc (ctx.cr, 8, 8, 6, 0, 2 * G_PI);
                                  cairo_set_fill_rule (
                                      ctx.cr, CAIRO_FILL_RULE_EVEN_ODD);
                                  cairo_fill (ctx.cr);
                                });
  s->mask = GTK_TOGGLE_BUTTON (mask);
  gtk_widget_add_css_class (mask, "flat");
  gtk_box_append (row, mask);
  gtk_widget_set_sensitive (mask, bool (context.take_canvas));
  if (context.take_canvas)
    s->links.push_back (
        gtk::connect (mask, "toggled", [s] { s->preview (); }));
  auto *formula = move (row, "formula");
  gtk_widget_set_hexpand (formula, true);
  auto *expander = gtk_expander_new (_ (expanded.label));
  gtk_box_append (box, expander);
  auto *body = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 4));
  gtk_expander_set_child (GTK_EXPANDER (expander), GTK_WIDGET (body));
  if (context.preferences)
    {
      gtk_expander_set_expanded (GTK_EXPANDER (expander),
                                 context.preferences->get (expanded));
      s->links.push_back (gtk::connect (
          expander, "notify::expanded",
          [s, expander]
            {
              s->context.preferences->set (
                  expanded,
                  bool (gtk_expander_get_expanded (GTK_EXPANDER (expander))));
            }));
    }
  s->filter = gtk_check_button_new_with_label (_ ("use guided filter"));
  gtk_widget_set_tooltip_text (
      s->filter,
      _ ("spatially modulate the strength of the curves with an edge-aware "
         "guided filter, based on local saturation, to reduce halos"));
  gtk_box_append (body, s->filter);
  s->links.push_back (gtk::connect (
      s->filter, "toggled",
      [s] (GtkCheckButton *button)
        {
          auto p = s->context.find<satcurvergb_settings> (s->id);
          const bool active = gtk_check_button_get_active (button);
          if (p && p->use_guided_filter != active)
            {
              p->use_guided_filter = active;
              s->submit (*p);
            }
        }));
  s->sliders = gtk_box_new (GTK_ORIENTATION_VERTICAL, 4);
  gtk_box_append (body, s->sliders);
  for (const char *key : { "gf_radius", "gf_feathering", "gf_protect_center",
                           "gf_protect_width", "noise_protection" })
    move (GTK_BOX (s->sliders), key);
  s->links.push_back (
      gtk::connect (panel.widget, "unmap", [s] { s->close (); }));
  auto *focus = gtk_event_controller_focus_new ();
  s->links.push_back (gtk::connect (focus, "leave",
                                    [s]
                                      {
                                        if (s->claim)
                                          s->close ();
                                      }));
  gtk_widget_add_controller (panel.widget, focus);
  s->update (present (context.find (id)));
  panel.primary = formula;
  panel.reset = [state] { state->close (); };
  panel.refresh
      = [state, refresh = std::move (panel.refresh)] (const instance &item)
    {
      if (!state->bound)
        return;
      refresh (item);
      state->update (item);
    };
  panel.input_histogram = [state] (const scope_counts *counts)
    {
      if (state->bound)
        {
          state->histogram = counts ? std::optional (*counts) : std::nullopt;
          gtk_widget_queue_draw (state->area);
        }
    };
  panel.unbind = [state, unbind = std::move (panel.unbind)]
    {
      state->bound = false;
      state->links.clear ();
      state->close ();
      unbind_input (state->area);
      state->finish (true);
      unbind ();
    };
  return panel;
}
}
