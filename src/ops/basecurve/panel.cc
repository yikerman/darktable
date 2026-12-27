/*
    This file is part of darktable,
    Copyright (C) 2010-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "settings.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/desktop/curve.h"
#include "ui/panels/operation_gui.hpp"

#include <glib/gi18n.h>
#include <utility>

namespace dt::ops
{
namespace
{
using s = basecurve_settings;
struct panel
{
  panel_context context;
  instance_id id;
  GtkWidget *graph{}, *shift{}, *bias{};
  std::optional<gesture> editing{};
  double base = 0;

  curve_view
  view (const s &p) const
  {
    return { .method = p.method,
             .style = curve_style::base,
             .maximum = 100,
             .log_x = base,
             .log_y = base };
  }
  void
  refresh (const s &p) const
  {
    set_curve (graph, p.points, view (p));
    gtk_widget_set_visible (shift, p.exposure_fusion != 0);
    gtk_widget_set_visible (bias, p.exposure_fusion != 0);
    bauhaus::set_value (bias, p.exposure_bias);
  }
  void
  edit (drag_phase phase, auto update)
  {
    if (phase == drag_phase::begin)
      {
        if (context.find (id))
          editing = context.actions.begin (context.editor.id (), id);
      }
    else if (phase == drag_phase::update)
      {
        if (auto p = context.find<s> (id); p && editing)
          {
            update (*p);
            context.actions.send (context.editor.id (),
                                  replace_settings{ id, *p, editing });
          }
      }
    else if (const auto token = std::exchange (editing, {}))
      context.actions.send (token->session,
                            end_drag{ *token, phase == drag_phase::cancel });
  }

  void
  reset () const
  {
    if (auto p = context.find<s> (id))
      {
        const s initial
            = context.preferred ? context.preferred (id).as<s> () : s{};
        p->method = initial.method;
        p->points = initial.points;
        context.actions.send (context.editor.id (),
                              replace_settings{ id, *p });
      }
  }
};
}

panel_content
basecurve_panel (const panel_context &context, instance_id id)
{
  auto fields = field_panel (context, id);
  auto *box = GTK_BOX (fields.widget);
  auto state = std::make_shared<panel> (context, id);
  const auto p = present (context.find<s> (id));
  state->graph = curve_editor (
      _ ("curve"), p.points,
      { [state] (drag_phase phase, std::size_t, const curve_points &points)
          { state->edit (phase, [&] (s &next) { next.points = points; }); },
        [state] { state->reset (); } },
      state->view (p));
  gtk_widget_set_tooltip_text (
      state->graph,
      _ ("abscissa: input, ordinate: output. works on RGB channels"));
  auto *square = gtk_aspect_frame_new (.5, .5, 1, false);
  gtk_aspect_frame_set_child (GTK_ASPECT_FRAME (square), state->graph);
  gtk_box_prepend (box, square);
  state->shift = field_control (fields, "exposure_stops");
  const auto &bias = slider_spec (s::name, "exposure_bias");
  auto limits = field_limits (bias);
  // a double-click centers the bracket even though a new edit lifts shadows
  limits.reset = 0;
  state->bias = bauhaus::slider (
      _ (bias.label), limits, p.exposure_bias,
      [state] (drag_phase phase, double value)
        {
          state->edit (phase, [value] (s &next)
                         { next.exposure_bias = float (value); });
        });
  gtk_widget_set_tooltip_text (state->bias, _ (bias.tooltip));
  gtk::attach<field_address> (state->bias, id, bias.key);
  gtk_box_append (box, state->bias);
  auto *scale = bauhaus::slider (
      _ ("scale for graph"), { .min = 0, .max = 40, .digits = 2 }, 0,
      [state] (drag_phase phase, double value)
        {
          if (phase == drag_phase::update || phase == drag_phase::cancel)
            {
              state->base = value;
              if (auto next = state->context.find<s> (state->id))
                set_curve (state->graph, next->points, state->view (*next));
            }
        });
  gtk_box_append (box, scale);
  state->refresh (p);
  fields.refresh
      = [state, refresh = std::move (fields.refresh)] (const instance &item)
    {
      refresh (item);
      state->refresh (item.params.as<s> ());
    };
  fields.unbind = [state, scale, unbind = std::move (fields.unbind)]
    {
      unbind_curve (state->graph);
      bauhaus::set_change (state->bias, {});
      bauhaus::set_change (scale, {});
      unbind ();
    };
  return fields;
}
}
