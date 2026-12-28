/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/accelerators.hpp"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/shortcuts.hpp"

#include <algorithm>
#include <cmath>
#include <glib/gi18n.h>
#include <utility>

namespace dt
{
const field_spec *
shortcuts::field (const shortcut_target &target)
{
  const auto *spec = parameter (target);
  return spec && !spec->hidden ? spec : nullptr;
}

const field_spec *
shortcuts::parameter (const shortcut_target &target)
{
  if (const auto *op = find_operation (target.operation))
    for (const auto &spec : op->fields)
      if (spec.key == target.name
          && (std::holds_alternative<float> (spec.initial)
              || std::holds_alternative<std::int32_t> (spec.initial)
              || std::holds_alternative<bool> (spec.initial)))
        return &spec;
  return nullptr;
}

const field_spec &
slider_spec (std::string_view name, std::string_view key)
{
  const auto &fields = operation (name).fields;
  const auto field = std::ranges::find (fields, key, &field_spec::key);
  pre (field != fields.end ());
  return *field;
}

double
display_value (const field_spec &field, double authored)
{
  // valid_fields admits float (max), which can exceed the double bound
  const auto shown
      = std::clamp (authored, field.min, field.max) * field.display_scale;
  return shown == 0 ? 0 : shown;
}

bauhaus::limits
field_limits (const field_spec &field)
{
  if (auto *b = std::get_if<bool> (&field.initial))
    return { 0, 1, 1, double (*b), 0 };
  const auto scale = field.display_scale;
  const auto *f = std::get_if<float> (&field.initial);
  const double reset
      = f ? double (*f) : std::get<std::int32_t> (field.initial);
  const auto [lo, hi] = std::minmax ({ field.min * scale, field.max * scale });
  const auto [soft_lo, soft_hi]
      = std::minmax ({ field.soft_min * scale, field.soft_max * scale });
  return { lo,
           hi,
           field.step * std::abs (scale),
           display_value (field, reset),
           field.digits,
           soft_lo,
           soft_hi,
           field.suffix ? field.suffix : "",
           false,
           field.reciprocal_step / scale };
}

static const char *
_key (exposure_field field)
{
  switch (field)
    {
    case exposure_field::ev:
      return "ev";
    case exposure_field::black:
      return "black";
    case exposure_field::percentile:
      return "percentile";
    case exposure_field::target:
      return "target";
    case exposure_field::deflicker:
      return "deflicker";
    case exposure_field::compensate_bias:
      return "compensate_bias";
    case exposure_field::compensate_highlights:
      return "compensate_highlights";
    }
  g_assert_not_reached ();
}

std::optional<exposure_field>
exposure_key (std::string_view key)
{
  using enum exposure_field;
  for (const auto field : { ev, black, percentile, target, deflicker,
                            compensate_bias, compensate_highlights })
    if (_key (field) == key)
      return field;
  return {};
}

static double
_stepped (const field_spec &field, double x, int steps)
{
  const auto bounds = field_limits (field);
  const double value = display_value (field, x);
  return bounds.stepped (value, steps, std::min (bounds.soft_min, value),
                         std::max (bounds.soft_max, value))
         / field.display_scale;
}

GtkWidget *
exposure_control (exposure_target target, edit_session &editor,
                  edit_actions &actions, edit_events &events,
                  std::optional<exposure_settings> defaults)
{
  const auto &field
      = slider_spec (exposure_settings::name, _key (target.field));
  auto bounds = field_limits (field);
  if (defaults)
    bounds.reset
        = display_value (field, exposure_value (*defaults, target.field));
  const auto root = editor.current ();
  const auto item
      = std::ranges::find (root->stack, target.instance, &instance::id);
  std::string label = _ (field.label);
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
  auto *widget = bauhaus::slider (label.c_str (), bounds, bounds.reset, {});
  gtk::attach<field_address> (widget, target.instance, field.key);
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
      const auto &spec = slider_spec (exposure_settings::name, _key (field));
      const auto value
          = _stepped (spec, exposure_value (*e, field), shortcut.steps);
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
      if (field == fields.end () || field->hidden)
        return false;
      auto next = item->params;
      auto value = next.fields.at (shortcut.field);
      if (auto *f = std::get_if<float> (&value))
        *f = float (_stepped (*field, *f, shortcut.steps));
      else if (auto *i = std::get_if<std::int32_t> (&value))
        *i = std::int32_t (
            std::lround (_stepped (*field, *i, shortcut.steps)));
      else
        return false;
      next.patch ({ { shortcut.field, value } });
      return actions.send (editor.id (),
                           replace_settings{ item->id, std::move (next) })
             != action_result::rejected;
    }
  return false;
}
}
