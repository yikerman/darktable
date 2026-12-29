/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/shortcuts.hpp"

#include <algorithm>
#include <cmath>
#include <glib/gi18n.h>
#include <map>
#include <stdexcept>
#include <utility>

namespace dt
{
const panel_element *
panel_element::find (const shortcut_target &target)
{
  for (const auto &element : list (target.operation))
    if (target.name == element.key)
      return &element;
  return nullptr;
}

const char *
panel_element::type_name () const
{
  switch (type)
    {
    case kind::slider:
      return _ ("slider");
    case kind::dropdown:
      return _ ("dropdown");
    case kind::button:
      return _ ("button");
    case kind::toggle:
      return _ ("toggle");
    case kind::tab:
      return _ ("tab");
    case kind::graph:
    case kind::passive:
      return _ ("graph");
    }
  std::unreachable ();
}

namespace shortcuts
{
std::vector<shortcut_effect>
effects_for (const shortcut_target &target)
{
  using enum shortcut_effect;
  if (target.operation.empty ())
    return { activate };
  if (!find_operation (target.operation))
    return {};
  if (target.name.empty ())
    return { focus, toggle, reset };
  if (const auto *element = panel_element::find (target))
    {
      using kind = panel_element::kind;
      switch (element->type)
        {
        case kind::button:
        case kind::passive:
          return { activate };
        case kind::toggle:
          return { toggle, on, off };
        case kind::tab:
          return { activate, up, down, reset };
        case kind::dropdown:
          // keep saved toggle bindings for a switch presented as a dropdown
          return { edit, up, down, reset, top, bottom, set, toggle, on, off };
        case kind::slider:
          return { edit, up, down, reset, top, bottom, set };
        case kind::graph:
          return { element->effects.begin (), element->effects.end () };
        }
    }
  const auto *spec = parameter (target);
  if (!spec)
    return {};
  if (std::holds_alternative<bool> (spec->initial))
    return { toggle, on, off, reset };
  return { edit, up, down, reset, top, bottom, set };
}

}

bool
action_spec::available (std::string_view view) const
{
  return views.empty () || std::ranges::find (views, view) != views.end ();
}

action_list::handle
action_list::add (action_spec spec)
{
  if (find (spec.name))
    throw std::invalid_argument ("duplicate action - " + spec.name);
  auto entry = std::make_shared<const action_spec> (std::move (spec));
  std::erase_if (entries, [] (const auto &e) { return e.expired (); });
  entries.push_back (entry);
  if (changed)
    changed ();
  return entry;
}

action_list::handle
action_list::find (std::string_view name) const
{
  for (const auto &entry : entries)
    if (auto spec = entry.lock (); spec && spec->name == name)
      return spec;
  return {};
}

std::vector<action_list::handle>
action_list::list (std::string_view view,
                   std::optional<action_place> place) const
{
  std::vector<handle> result;
  for (const auto &entry : entries)
    if (auto spec = entry.lock ();
        spec && spec->available (view) && (!place || spec->place == place))
      result.push_back (std::move (spec));
  std::ranges::stable_sort (result, {},
                            [] (const auto &spec) { return spec->position; });
  return result;
}

action_list::handle
action_list::match (accelerator input, std::string_view view) const
{
  const auto hit = lookup (
      { inputs::kind::key, input.key, 0, unsigned (input.modifiers) }, view);
  return hit && hit->target.operation.empty () ? find (hit->target.name)
                                               : nullptr;
}

std::vector<action_list::handle>
action_list::all () const
{
  std::vector<handle> result;
  for (const auto &entry : entries)
    if (auto p = entry.lock ())
      result.push_back (std::move (p));
  return result;
}

bool
action_list::available (const shortcut_target &target,
                        std::string_view view) const
{
  if (!target.operation.empty ())
    return view == "darkroom" && find_operation (target.operation);
  const auto spec = find (target.name);
  return spec && spec->available (view);
}

static shortcut
_default (accelerator key, const action_spec &action)
{
  return { { inputs::kind::key, key.key, 0, unsigned (key.modifiers) },
           { action.name } };
}

static const shortcut_set field_defaults{
  { { inputs::kind::key, GDK_KEY_e },
    { "ev", "exposure", shortcut_effect::edit } },
  { { inputs::kind::key, GDK_KEY_c }, { "", "crop", shortcut_effect::focus } }
};

shortcut_set
action_list::bindings () const
{
  shortcut_set result;
  for (const auto &s : custom)
    if (!s.disabled)
      result.push_back (s);
  if (load_defaults)
    {
      const auto add = [&] (shortcut s)
        {
          if (std::ranges::none_of (custom,
                                    [&] (const shortcut &user)
                                      {
                                        return user.input == s.input
                                               && user.target == s.target;
                                      }))
            result.push_back (std::move (s));
        };
      for (const auto &spec : all ())
        for (const auto &key : spec->keys)
          add (_default (key, *spec));
      for (const auto &s : field_defaults)
        add (s);
    }
  return result;
}

std::optional<shortcut>
action_list::lookup (inputs::control input, std::string_view view) const
{
  for (const auto &s : custom)
    if (s.input == input && !s.disabled && available (s.target, view))
      return s;
  if (!load_defaults || input.type != inputs::kind::key)
    return {};
  const auto muted = [&] (shortcut s)
    {
      s.disabled = true;
      return std::ranges::contains (custom, s);
    };
  std::optional<shortcut> general;
  for (const auto &weak : entries)
    if (const auto spec = weak.lock (); spec && spec->available (view))
      for (const auto &key : spec->keys)
        if (input.code == key.key
            && input.modifiers == unsigned (key.modifiers))
          {
            auto s = _default (key, *spec);
            if (muted (s))
              continue;
            if (!spec->views.empty ())
              return s;
            if (!general)
              general = std::move (s);
          }
  for (const auto &s : field_defaults)
    if (s.input == input && available (s.target, view) && !muted (s))
      return s;
  return general;
}

std::optional<accelerator>
action_list::first_key (std::string_view action, std::string_view view) const
{
  const auto key = [&] (inputs::control input) -> std::optional<accelerator>
    {
      const auto hit = lookup (input, view);
      if (hit && hit->target.operation.empty () && hit->target.name == action)
        return accelerator{ input.code, GdkModifierType (input.modifiers) };
      return {};
    };
  for (const auto &s : custom)
    if (!s.disabled && s.input.type == inputs::kind::key
        && s.target.name == action)
      if (const auto k = key (s.input))
        return k;
  if (const auto spec = find (action))
    for (const auto &k : spec->keys)
      if (const auto result = key (_default (k, *spec).input))
        return result;
  return {};
}

bool
action_list::overlaps (const shortcut &a, const shortcut &b) const
{
  if (a.input != b.input)
    return false;
  if (!a.target.operation.empty ())
    return available (b.target, "darkroom");
  if (!b.target.operation.empty ())
    return available (a.target, "darkroom");
  const auto left = find (a.target.name), right = find (b.target.name);
  if (!left || !right)
    return a.target.name == b.target.name;
  return left->views.empty ()
         || std::ranges::any_of (left->views, [&] (const auto &v)
                                   { return right->available (v); });
}

shortcut_set
action_list::conflicts (const shortcut &next) const
{
  auto result = bindings ();
  std::erase_if (result, [&] (const shortcut &s)
                   { return s.target == next.target || !overlaps (s, next); });
  return result;
}

void
action_list::validate (const shortcut_set &changes, bool importing) const
{
  // a script may register its action after preferences have loaded.
  // an explicit import must be usable with the current inventory
  std::map<inputs::control, std::vector<const shortcut *>> active;
  for (const auto &s : changes)
    {
      const auto &target = s.target;
      if (!std::ranges::contains (shortcuts::effects_for (target),
                                  target.effect)
          || (target.operation.empty ()
              && (target.instance || target.speed != 1
                  || (importing && !find (target.name)))))
        throw std::invalid_argument (_ ("invalid shortcut target"));
      if (s.disabled)
        continue;
      auto &same = active[s.input];
      for (const auto *prior : same)
        if (overlaps (*prior, s))
          throw std::invalid_argument (_ ("conflicting shortcuts"));
      same.push_back (&s);
    }
}

shortcut_set
action_list::assign (const shortcut &next) const
{
  auto result = custom;
  std::erase_if (result,
                 [&] (const shortcut &s)
                   {
                     return (!s.disabled && overlaps (s, next))
                            || (s.input == next.input
                                && s.target == next.target);
                   });
  result.push_back (next);
  return result;
}

shortcut_set
action_list::remove (const shortcut &old) const
{
  auto result = custom;
  std::erase (result, old);
  const auto action
      = old.target.operation.empty () ? find (old.target.name) : nullptr;
  if (std::ranges::contains (field_defaults, old)
      || (action
          && std::ranges::any_of (
              action->keys, [&] (const accelerator &key)
                { return _default (key, *action) == old; })))
    {
      auto muted = old;
      muted.disabled = true;
      result.push_back (std::move (muted));
    }
  return result;
}

void
action_list::replace (shortcut_set changes, bool defaults)
{
  if (custom == changes && load_defaults == defaults)
    return;
  validate (changes, false);
  custom = std::move (changes);
  load_defaults = defaults;
  if (changed)
    changed ();
}

std::string
write_shortcuts (const shortcut_set &bindings)
{
  GVariantBuilder builder;
  g_variant_builder_init (&builder, G_VARIANT_TYPE ("a(uuuussuidb)"));
  for (const auto &[input, target, disabled] : bindings)
    g_variant_builder_add (&builder, "(uuuussuidb)", unsigned (input.type),
                           input.code, input.device, input.modifiers,
                           target.name.c_str (), target.operation.c_str (),
                           unsigned (target.effect), target.instance,
                           target.speed, int (disabled));
  g_autoptr (GVariant) data
      = g_variant_ref_sink (g_variant_builder_end (&builder));
  g_autofree char *text = g_variant_print (data, false);
  return text;
}

shortcut_set
read_shortcuts (const std::string &text)
{
  const auto invalid
      = [] { throw std::invalid_argument (_ ("invalid shortcut list")); };
  if (text.size () > 1024 * 1024
      || !g_utf8_validate (text.data (), text.size (), nullptr))
    invalid ();
  g_autoptr (GVariant) data
      = g_variant_parse (G_VARIANT_TYPE ("a(uuuussuidb)"), text.c_str (),
                         nullptr, nullptr, nullptr);
  if (!data || g_variant_n_children (data) > 4096)
    invalid ();
  shortcut_set out;
  for (std::size_t i = 0; i < g_variant_n_children (data); ++i)
    {
      unsigned type, code, device, mods, effect;
      const char *name, *operation;
      int instance, disabled;
      double speed;
      g_variant_get_child (data, i, "(uuuu&s&suidb)", &type, &code, &device,
                           &mods, &name, &operation, &effect, &instance,
                           &speed, &disabled);
      if (type > unsigned (inputs::kind::axis) || device > 255
          || (mods & ~unsigned (gtk_accelerator_get_default_mod_mask ()))
          || effect > unsigned (shortcut_effect::left)
          || !(*name || *operation) || instance < -999 || instance > 999
          || !std::isfinite (speed) || std::abs (speed) > 1000000)
        invalid ();
      switch (inputs::kind (type))
        {
        case inputs::kind::key:
          if (!code || device || !gdk_keyval_name (code))
            invalid ();
          break;
        case inputs::kind::button:
          if (!code || device || (code == GDK_BUTTON_PRIMARY && !mods))
            invalid ();
          break;
        case inputs::kind::scroll:
          if (device || code > 1)
            invalid ();
          break;
        case inputs::kind::knob:
        case inputs::kind::note:
          if (code > 127 || mods)
            invalid ();
          break;
        case inputs::kind::axis:
          if (code > 7 || mods)
            invalid ();
          break;
        case inputs::kind::pad:
          if (code > 255 || mods)
            invalid ();
          break;
        }
      out.push_back (
          { { inputs::kind (type), code, device, mods },
            { name, operation, shortcut_effect (effect), instance, speed },
            bool (disabled) });
    }
  return out;
}
}
