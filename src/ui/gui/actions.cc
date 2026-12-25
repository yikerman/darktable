/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/actions.hpp"

#include <algorithm>
#include <stdexcept>

namespace dt
{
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
  for (const auto &key : entry->keys)
    bindings.push_back ({ key, entry->name });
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
  handle general;
  for (const auto &binding : bindings)
    if (binding.input == input)
      if (auto spec = find (binding.action); spec && spec->available (view))
        {
          if (!spec->views.empty ())
            return spec;
          if (!general)
            general = std::move (spec);
        }
  return general;
}
}
