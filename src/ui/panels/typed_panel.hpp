/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ui/libs/modulegroups.hpp"
#include <algorithm>
#include <cmath>
#include <glib/gi18n.h>
#include <utility>

namespace dt
{
// controls for stack entries with structural settings, such as sensor
// reconstruction. every change replaces one complete value through
// edit_actions
template <class T> class typed_panel
{
  struct state
  {
    panel_context context;
    instance_id id;
    std::optional<gesture> drag{};
    std::vector<std::function<void (const T &)>> refresh{};
    bool attached = true;
    std::vector<GtkWidget *> sliders{};

    std::optional<T>
    current () const
    {
      return context.find<T> (id);
    }

    void
    finish (bool cancel)
    {
      if (auto token = std::exchange (drag, {}))
        context.actions.send (token->session, end_drag{ *token, cancel });
    }

    void
    change (drag_phase phase, auto update)
    {
      if (!attached)
        return;
      const auto session = context.editor.id ();
      if (phase == drag_phase::begin)
        drag = context.actions.begin (session, id);
      else if (phase == drag_phase::update)
        {
          const auto now = current ();
          if (!drag || !now)
            return;
          auto p = *now;
          update (p);
          context.actions.send (session,
                                replace_settings{ id, std::move (p), drag });
        }
      else
        finish (phase == drag_phase::cancel);
    }
  };

  std::shared_ptr<state> owner;
  GtkBox *box;
  GtkWidget *primary = nullptr;

  GtkWidget *
  append (GtkWidget *widget, const field_spec &spec)
  {
    gtk::attach<field_address> (widget, owner->id, spec.key);
    if (spec.tooltip)
      gtk_widget_set_tooltip_text (widget, _ (spec.tooltip));
    if (!primary)
      primary = widget;
    gtk_box_append (box, widget);
    return widget;
  }

public:
  typed_panel (const panel_context &c, instance_id id)
      : owner (std::make_shared<state> (c, id)),
        box (GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 4)))
  {
  }

  template <typename V>
  GtkWidget *
  choose (std::string_view key, V T::*field,
          const std::vector<bauhaus::option> &options,
          std::optional<int> reset = {}, std::function<void (T &)> adjust = {})
  {
    const auto &spec = slider_spec (T::name, key);
    auto change = [field, adjust = std::move (adjust)] (const settings &params,
                                                        int value) -> settings
      {
        auto p = params.as<T> ();
        p.*field = V (value);
        if (adjust)
          adjust (p);
        return p;
      };
    auto *w = bauhaus::chooser (
        _ (spec.label), options, int (present (owner->current ()).*field),
        [weak = std::weak_ptr (owner), change] (int value)
          {
            auto s = weak.lock ();
            const auto *now
                = s && s->attached ? s->context.find (s->id) : nullptr;
            if (!now)
              return;
            s->context.actions.send (
                s->context.editor.id (),
                replace_settings{ s->id, change (now->params, value) });
          },
        reset.value_or (int (T{}.*field)));
    gtk::attach<choice_change> (w, std::move (change));
    owner->refresh.emplace_back (
        [field, w] (const T &p) { bauhaus::set_choice (w, int (p.*field)); });
    return append (w, spec);
  }

  template <typename V>
  GtkWidget *
  slider (std::string_view key, V T::*field, std::optional<double> reset = {})
  {
    const auto &spec = slider_spec (T::name, key);
    auto limits = field_limits (spec);
    const auto scale = spec.display_scale;
    if (reset)
      limits.reset = display_value (spec, *reset);
    auto *w = bauhaus::slider (
        _ (spec.label), limits,
        display_value (spec, present (owner->current ()).*field),
        [weak = std::weak_ptr (owner), field, scale] (drag_phase phase,
                                                      double value)
          {
            if (auto s = weak.lock ())
              s->change (phase,
                         [=] (T &p)
                           {
                             if constexpr (std::is_integral_v<V>)
                               p.*field = V (std::lround (value / scale));
                             else
                               p.*field = V (value / scale);
                           });
          });
    owner->sliders.push_back (w);
    owner->refresh.emplace_back (
        [field, w, &spec] (const T &p)
          { bauhaus::set_value (w, display_value (spec, p.*field)); });
    return append (w, spec);
  }

  panel_content
  content (std::function<void (const T &)> update = {})
  {
    if (update)
      {
        update (present (owner->current ()));
        owner->refresh.push_back (std::move (update));
      }
    return { GTK_WIDGET (box),
             [s = owner]
               {
                 for (auto *w : s->sliders)
                   bauhaus::set_change (w, {});
                 s->attached = false;
                 s->finish (true);
               },
             [s = owner] (const instance &entry)
               {
                 if (s->attached)
                   for (auto &refresh : s->refresh)
                     refresh (entry.params.as<T> ());
               },
             primary };
  }
};
}
