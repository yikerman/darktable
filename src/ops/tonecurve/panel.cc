/*
    This file is part of darktable,
    Copyright (C) 2009-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/analysis.h"
#include "settings.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/desktop/curve.h"
#include "ui/panels/operation_gui.hpp"
#include "ui/panels/tabs.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <glib/gi18n.h>
#include <utility>

namespace dt::ops
{
std::span<const panel_element>
tonecurve_actions ()
{
  static constexpr std::array tabs{ tab_element ("channel/L", N_ ("L")),
                                    tab_element ("channel/a", N_ ("a")),
                                    tab_element ("channel/b", N_ ("b")) };
  return tabs;
}

namespace
{
using settings = tonecurve_settings;

struct panel
{
  panel_context context;
  instance_id id;
  GtkWidget *tabs{}, *graph{}, *preserve{}, *scale{}, *interpolation_control{},
      *picker{};
  std::array<GtkToggleButton *, 3> buttons{};
  gtk::connections links{};
  std::optional<gesture> editing{};
  std::optional<picked_colors> sample{};
  std::vector<picker_values> live{};
  std::optional<scope_counts> histogram{};
  std::shared_ptr<const edit_session::snapshot> pending{};
  bool attached = true;
  int channel = 0;
  double base = 0;

  void
  paint (const paint_context &ctx) const
  {
    auto *cr = ctx.cr;
    const auto w = ctx.width, h = ctx.height;
    if (channel)
      {
        auto *gradient = cairo_pattern_create_linear (h, 0, 0, w);
        if (channel == 1)
          {
            cairo_pattern_add_color_stop_rgba (gradient, 0, 1, 0, 192. / 255,
                                               .5);
            cairo_pattern_add_color_stop_rgba (gradient, 1, 0, 231. / 255,
                                               181. / 255, .5);
          }
        else
          {
            cairo_pattern_add_color_stop_rgba (gradient, 0, 215. / 255,
                                               182. / 255, 0, .5);
            cairo_pattern_add_color_stop_rgba (gradient, 1, 0, 30. / 255,
                                               195. / 255, .5);
          }
        cairo_pattern_add_color_stop_rgba (gradient, .5, .67, .67, .67, .5);
        cairo_set_source (cr, gradient);
        cairo_rectangle (cr, 0, 0, w, h);
        cairo_fill (cr);
        cairo_pattern_destroy (gradient);
      }
    if (histogram)
      draw_input_histogram (ctx, *histogram, context.linear_histogram (),
                            channel, true, channel ? 0 : base);
    const auto *item = context.find (id);
    if (!item || !item->enabled)
      return;
    const auto position = [&] (float value)
      {
        const double t = std::clamp (
            channel ? (value + 128.) / 256 : value / 100., 0., 1.);
        return w
               * (channel || !base
                      ? t
                      : std::log1p (base * t) / std::log1p (base));
      };
    const auto mark = [&] (const picker_values &value, bool local)
      {
        const auto left = position (value.minimum[channel]);
        const auto mean = position (value.mean[channel]);
        cairo_set_source_rgba (cr, local ? .7 : .5, local ? .5 : .7, .5,
                               local ? .35 : .15);
        cairo_rectangle (cr, left, 0, position (value.maximum[channel]) - left,
                         h);
        cairo_fill (cr);
        cairo_set_source_rgba (cr, local ? .9 : .5, .7, local ? .7 : .5, .5);
        cairo_set_line_width (cr, 3);
        cairo_move_to (cr, mean, 0);
        cairo_line_to (cr, mean, h);
        cairo_stroke (cr);
      };
    for (const auto &v : live)
      mark (v, false);
    if (!sample)
      return;
    mark (sample->input, true);
    cairo_set_source_rgb (cr, .95, .95, .95);
    cairo_set_font_size (cr, .05 * w);
    cairo_move_to (cr, .02 * w, .08 * h);
    cairo_show_text (cr, std::format ("{:.1f} / {:.1f} ({:+.1f})",
                                      sample->input.mean[channel],
                                      present (sample->output).mean[channel],
                                      present (sample->output).mean[channel]
                                          - sample->input.mean[channel])
                             .c_str ());
  }

  curve_view
  view (const settings &p) const
  {
    return { .method = p.methods[channel],
             .style = curve_style::lab,
             .minimum = channel ? -128. : 0.,
             .maximum = channel ? 128. : 100.,
             .log_x = channel ? 0 : base,
             .log_y = channel ? 0 : base,
             .background = [this] (const auto &ctx) { paint (ctx); } };
  }

  void
  update () const
  {
    if (const auto p = context.find<settings> (id))
      set_curve (graph, p->curves[channel], view (*p));
  }

  void
  refresh (const instance &item)
  {
    pending.reset ();
    const auto p = item.params.as<settings> ();
    const bool independent = p.space == tone_space::independent;
    if (!independent)
      channel = 0;
    gtk_toggle_button_set_active (buttons[channel], true);
    if (item.params == defaults (settings::name))
      {
        base = 0;
        sample.reset ();
        bauhaus::set_value (scale, 0);
      }
    gtk_widget_set_visible (tabs, independent);
    gtk_widget_set_visible (preserve, p.space == tone_space::rgb);
    bauhaus::set_choice (interpolation_control, int (p.methods[0]));
    set_curve (graph, p.curves[channel], view (p));
  }

  void
  pick (bool area)
  {
    if (!context.find (id))
      return;
    context.arm ({ picker, id, measurement_space::lab, false,
                   area ? sample_extent::area : sample_extent::point, true },
                 pending,
                 [this] (const picked_colors &reading)
                   {
                     sample = reading;
                     gtk_widget_queue_draw (graph);
                   });
  }

  void
  edit (drag_phase phase, const curve_points &points)
  {
    if (phase == drag_phase::begin)
      {
        if (context.find (id))
          editing = context.actions.begin (context.editor.id (), id);
      }
    else if (phase == drag_phase::update)
      {
        if (auto p = context.find<settings> (id); p && editing)
          {
            p->curves[channel] = points;
            context.actions.send (context.editor.id (),
                                  replace_settings{ id, *p, editing });
          }
      }
    else if (const auto token = std::exchange (editing, {}))
      context.actions.send (context.editor.id (),
                            end_drag{ *token, phase == drag_phase::cancel });
  }

  void
  reset ()
  {
    if (auto p = context.find<settings> (id))
      {
        p->curves[channel] = settings{}.curves[channel];
        p->methods[channel] = interpolation::monotone_hermite;
        context.actions.send (context.editor.id (),
                              replace_settings{ id, *p });
      }
  }

  void
  build_tabs (GtkBox *row)
  {
    tabs = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_box_set_homogeneous (GTK_BOX (tabs), true);
    gtk_widget_add_css_class (tabs, "linked");
    gtk_box_append (row, tabs);
    const std::array labels{ _ ("L"), _ ("a"), _ ("b") };
    const std::array hints{ _ ("tonecurve for L channel"),
                            _ ("tonecurve for a channel"),
                            _ ("tonecurve for b channel") };
    for (int i = 0; i < 3; ++i)
      {
        auto *tab = gtk_toggle_button_new_with_label (labels[i]);
        buttons[i] = GTK_TOGGLE_BUTTON (tab);
        gtk_widget_set_tooltip_text (tab, hints[i]);
        gtk_widget_set_size_request (tab, 44, -1);
        gtk_widget_add_css_class (tab, "flat");
        gtk_box_append (GTK_BOX (tabs), tab);
        if (i)
          gtk_toggle_button_set_group (buttons[i], buttons.front ());
        else
          gtk_toggle_button_set_active (buttons.front (), true);
        links.push_back (
            gtk::connect (tab, "toggled",
                          [this, i] (GtkToggleButton *button)
                            {
                              if (gtk_widget_get_visible (tabs)
                                  && gtk_toggle_button_get_active (button))
                                {
                                  channel = i;
                                  update ();
                                }
                            }));
      }
    picker = bauhaus::picker_button (_ ("pick color"));
    gtk_widget_set_hexpand (picker, true);
    gtk_widget_set_halign (picker, GTK_ALIGN_END);
    gtk_widget_set_tooltip_text (picker,
                                 _ ("pick GUI color from image\nctrl+click or "
                                    "right-click to select an area"));
    gtk_widget_set_sensitive (picker, bool (context.pick_area));
    links.push_back (
        gtk::connect (picker, "clicked", [this] { pick (false); }));
    bind_input (picker,
                { .secondary = [this] (pointer_sample) { pick (true); },
                  .capture = true,
                  .press =
                      [this] (pointer_sample p)
                    {
                      if (p.modifiers != GDK_CONTROL_MASK)
                        return false;
                      pick (true);
                      return true;
                    } });
    gtk_box_append (row, picker);
  }
};
}

panel_content
tonecurve_panel (const panel_context &context, instance_id id)
{
  auto fields = field_panel (context, id);
  gtk_widget_set_margin_start (fields.widget, 9);
  gtk_widget_set_margin_end (fields.widget, 9);
  auto *box = GTK_BOX (fields.widget);
  const auto state = std::make_shared<panel> (panel{ context, id });
  const auto p = present (context.find<settings> (id));
  auto *row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);
  state->build_tabs (GTK_BOX (row));
  gtk_box_insert_child_after (box, row, fields.primary);
  state->graph = curve_editor (
      _ ("curve"), p.curves[0],
      { [state] (drag_phase phase, std::size_t, const curve_points &points)
          { state->edit (phase, points); }, [state] { state->reset (); },
        context.graph (id) },
      state->view (p));
  gtk_box_insert_child_after (box, state->graph, row);
  const auto &spec = slider_spec (settings::name, "interpolation");
  std::vector<bauhaus::option> options;
  for (const auto *label : spec.choices)
    options.push_back ({ int (options.size ()), _ (label) });
  state->interpolation_control = bauhaus::chooser (
      _ (spec.label), options, int (p.methods[0]),
      [weak = std::weak_ptr (state)] (int method)
        {
          if (auto self = weak.lock (); self && self->attached)
            if (auto current = self->context.find<settings> (self->id))
              {
                current->methods.fill (interpolation (method));
                self->context.actions.send (
                    self->context.editor.id (),
                    replace_settings{ self->id, *current });
              }
        },
      int (interpolation::monotone_hermite));
  gtk_widget_set_tooltip_text (state->interpolation_control, _ (spec.tooltip));
  gtk::attach<field_address> (state->interpolation_control, id, spec.key);
  gtk_box_insert_child_after (box, state->interpolation_control, state->graph);
  state->preserve = field_control (fields, "preserve_colors");
  state->scale = bauhaus::slider (
      _ ("scale for graph"), { .min = 0, .max = 40, .digits = 2 }, 0,
      [state] (drag_phase phase, double value)
        {
          if (phase == drag_phase::update || phase == drag_phase::cancel)
            {
              state->base = value;
              state->update ();
            }
        });
  gtk_box_append (box, state->scale);
  state->refresh (present (context.find (id)));
  fields.refresh
      = [state, refresh = std::move (fields.refresh)] (const instance &item)
    {
      refresh (item);
      state->refresh (item);
    };
  fields.unbind = [state, unbind = std::move (fields.unbind)]
    {
      state->attached = false;
      state->links.clear ();
      state->pending.reset ();
      unbind_input (state->picker);
      unbind_curve (state->graph);
      bauhaus::set_change (state->scale, {});
      unbind ();
    };
  fields.input_histogram = [state] (const scope_counts *value)
    {
      state->histogram = value ? std::optional (*value) : std::nullopt;
      gtk_widget_queue_draw (state->graph);
    };
  fields.samples = [state] (std::span<const picker_values>,
                            std::span<const picker_values> lab)
    {
      state->live.assign (lab.begin (), lab.end ());
      gtk_widget_queue_draw (state->graph);
    };
  bind_channels (fields, context, id, state->buttons, tonecurve_actions ());
  return fields;
}
}
