/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "develop/imageop_gui.hpp"

#include <algorithm>
#include <utility>

namespace dt
{
static constexpr char _subscription[] = "dt-exposure-subscription";

static double _value(const exposure &e, exposure_field field)
{
  switch(field)
  {
    case exposure_field::ev: return e.ev;
    case exposure_field::black: return e.black;
    case exposure_field::compensate_bias: return e.compensate_bias;
    case exposure_field::compensate_highlights: return e.compensate_highlights;
    case exposure_field::deflicker: return e.deflicker;
    case exposure_field::percentile: return e.percentile;
    case exposure_field::target: return e.target;
  }
  g_assert_not_reached();
}

static void _refresh(GtkWidget *slider, const edit &image, instance_id target, exposure_field field)
{
  const auto item = std::ranges::find(image.stack, target, &instance::id);
  const auto *e = item == image.stack.end() ? nullptr : std::get_if<exposure>(&item->params);
  gtk_widget_set_sensitive(slider, e != nullptr);
  if(e) bauhaus::set_value(slider, _value(*e, field));
}

void unbind_exposure(GtkWidget *slider)
{
  g_object_set_data(G_OBJECT(slider), _subscription, nullptr);
  // replacing the callback cancels the pending gesture through its original handler
  bauhaus::set_change(slider, {});
}

void bind_exposure(GtkWidget *slider, edit_session &editor, edit_actions &actions, edit_events &events,
                   instance_id target, exposure_field field)
{
  unbind_exposure(slider);
  const auto id = editor.id();
  auto listener = events.subscribe([=](const edit_event &event) {
    const auto *change = std::get_if<live_edit>(&event);
    if(change && change->session == id && std::ranges::find(change->affected, target) != change->affected.end())
      _refresh(slider, *change->root, target, field);
  });
  g_object_set_data_full(G_OBJECT(slider), _subscription, new edit_events::subscription(std::move(listener)),
                         [](gpointer data) { delete static_cast<edit_events::subscription *>(data); });

  bauhaus::set_change(slider, [=, &editor, &actions, token = std::optional<gesture>{}]
                      (drag_phase phase, double value) mutable {
    if(phase == drag_phase::begin)
      token = actions.begin(id, target, field);
    else if(phase == drag_phase::update)
    {
      const auto result = token ? actions.send(id, set_exposure{target, field, float(value), token})
                                : action_result::rejected;
      if(result == action_result::rejected || result == action_result::unchanged)
        _refresh(slider, *editor.current(), target, field);
    }
    else if(token)
    {
      const auto ending = std::exchange(token, {});
      actions.send(id, end_drag{*ending, phase == drag_phase::cancel});
    }
  });
  _refresh(slider, *editor.current(), target, field);
}
}
