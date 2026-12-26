/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/accelerators.hpp"

#include <algorithm>
#include <cmath>
#include <glib/gi18n.h>
#include <utility>

namespace dt
{
struct field_view
{
  const char *label;
  bauhaus::limits limits;
};

static field_view
_field (exposure_field field)
{
  switch (field)
    {
    case exposure_field::ev:
      return { _ ("exposure"),
               { -18, 18, .05, 0, 3, -3, 4, _ (" EV"), true } };
    case exposure_field::black:
      return { _ ("black level correction"),
               { -1, 1, .001, 0, 4, -.1, .1, {}, true } };
    case exposure_field::percentile:
      return { _ ("percentile"), { 0, 100, .1, 50, 2 } };
    case exposure_field::target:
      return { _ ("target level"), { -18, 18, .1, -4, 2 } };
    case exposure_field::deflicker:
      return { _ ("automatic"), { 0, 1, 1, 0, 0 } };
    case exposure_field::compensate_bias:
      return { _ ("compensate exposure bias"), { 0, 1, 1, 0, 0 } };
    case exposure_field::compensate_highlights:
      return { _ ("compensate highlight preservation"), { 0, 1, 1, 1, 0 } };
    }
  g_assert_not_reached ();
}

GtkWidget *
exposure_control (exposure_target target, edit_session &editor,
                  edit_actions &actions, edit_events &events,
                  std::optional<exposure_settings> defaults)
{
  auto field = _field (target.field);
  if (defaults)
    field.limits.reset = exposure_value (*defaults, target.field);
  const auto root = editor.current ();
  const auto item
      = std::ranges::find (root->stack, target.instance, &instance::id);
  std::string label = field.label;
  if (item != root->stack.end ())
    {
      if (!item->name.empty ())
        label += " (" + item->name + ")";
      else if (std::ranges::count_if (
                   root->stack, [] (const instance &i)
                     { return i.params.is<exposure_settings> (); })
               > 1)
        label += " " + std::to_string (target.instance.value);
    }
  auto *widget
      = bauhaus::slider (label.c_str (), field.limits, field.limits.reset, {});
  bind_exposure (widget, editor, actions, events, target.instance,
                 target.field);
  return widget;
}

bool
activate_shortcut (std::span<const exposure_shortcut> shortcuts, guint key,
                   GdkModifierType modifiers, edit_session &editor,
                   edit_actions &actions)
{
  for (const auto &shortcut : shortcuts)
    {
      if (shortcut.key != key || shortcut.modifiers != modifiers)
        continue;
      const auto [id, field] = shortcut.target;
      const auto root = editor.current ();
      const auto item = std::ranges::find (root->stack, id, &instance::id);
      if (item == root->stack.end ())
        return false;
      const auto e = item->params.find<exposure_settings> ();
      if (!e)
        return false;
      const auto value = exposure_value (*e, field)
                         + shortcut.steps * _field (field).limits.step;
      return actions.send (editor.id (),
                           set_exposure{ id, field, float (value) })
             != action_result::rejected;
    }
  return false;
}

bool
activate_shortcut (std::span<const operation_shortcut> shortcuts, guint key,
                   GdkModifierType modifiers, edit_session &editor,
                   edit_actions &actions)
{
  for (const auto &shortcut : shortcuts)
    {
      if (shortcut.key != key || shortcut.modifiers != modifiers)
        continue;
      const auto root = editor.current ();
      const auto item
          = std::ranges::find (root->stack, shortcut.instance, &instance::id);
      if (item == root->stack.end ())
        return false;
      if (item->params.name != shortcut.operation)
        return false;
      const auto &fields = operation (item->params.name).fields;
      const auto field
          = std::ranges::find (fields, shortcut.field, &field_spec::key);
      if (field == fields.end ())
        return false;
      const auto adjust = [&] (double x)
        {
          return std::clamp (x + shortcut.steps * field->step, field->min,
                             field->max);
        };
      auto next = item->params;
      auto &value = next.fields.at (shortcut.field);
      if (auto *f = std::get_if<float> (&value))
        *f = float (adjust (*f));
      else if (auto *i = std::get_if<std::int32_t> (&value))
        *i = std::int32_t (std::lround (adjust (*i)));
      else
        return false;
      return actions.send (editor.id (),
                           replace_settings{ item->id, std::move (next) })
             != action_result::rejected;
    }
  return false;
}
}
