/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/edit_session.h"

#include <algorithm>
#include <atomic>
#include <limits>
#include <stdexcept>
#include <utility>

namespace dt
{
static session_id
_next_session ()
{
  static std::atomic<std::uint64_t> next{ 1 };
  return session_id{ next.fetch_add (1, std::memory_order_relaxed) };
}

edit_session::edit_session (snapshot initial)
    : identity (_next_session ()), history{ initial }
{
}

void
edit_session::bind_frame (source_geometry original)
{
  pre (untouched () && !source);
  checked (check_frame (accepted (), original));
  source = original;
}

bool
edit_session::admits (const snapshot &next) const
{
  if (!source)
    return true;
  const auto result = check_frame (next, *source);
  if (!result && rejected_frame)
    rejected_frame (result.error ().reason);
  return result.has_value ();
}

void
edit_session::initialize (snapshot initial)
{
  if (!untouched () || !accepted ()->stack.empty ()
      || initial->source != accepted ()->source)
    throw std::logic_error ("cannot replace an active session");
  if (source)
    checked (check_frame (initial, *source));
  history.front () = initial;
}

void
edit_session::branch ()
{
  changes.erase (changes.begin () + applied, changes.end ());
}

void
edit_session::append (snapshot next)
{
  // selecting a row before a checkpoint and editing there also abandons
  // the checkpoint, even if a later edit reaches the same row number
  if (applied && cursor < changes[applied - 1].at)
    applied = 0;
  branch ();
  if (cursor < previous.size ())
    previous.erase (previous.begin () + cursor, previous.end ());
  history.erase (history.begin () + cursor + 1, history.end ());
  history.push_back (next);
  ++cursor;
}

edit_result
edit_session::apply (snapshot next)
{
  if (active)
    return edit_result::rejected;
  if (*next == *accepted ())
    return edit_result::unchanged;
  if (!admits (next))
    return edit_result::rejected;
  append (next);
  return edit_result::changed;
}

std::expected<instance_id, edit_error>
edit_session::next_instance () const
{
  instance_id last{};
  if (!dormant.empty ())
    last = dormant.rbegin ()->first;
  for (const auto &root : revisions ())
    for (const auto &item : root->stack)
      last = std::max (last, item.id);
  if (last.value == std::numeric_limits<std::int64_t>::max ())
    return std::unexpected (edit_error{ edit_problem::identities });
  return instance_id{ last.value + 1 };
}

std::expected<instance_id, edit_error>
edit_session::prepare (settings initial)
{
  const auto id = next_instance ();
  if (!id)
    return id;
  instance item{ *id, std::move (initial), false };
  if (const auto result = insert_default (*current (), item); !result)
    return std::unexpected (result.error ());
  dormant.emplace (*id, std::move (item));
  return id;
}

void
edit_session::discard (instance_id id)
{
  dormant.erase (id);
}

const instance *
edit_session::control (instance_id id) const
{
  const auto root = current ();
  if (const auto *item = find_instance (*root, id))
    return item;
  const auto slot = dormant.find (id);
  if (slot == dormant.end ()
      || std::ranges::any_of (
          root->stack, [&] (const instance &item)
            { return item.params.name == slot->second.params.name; }))
    return nullptr;
  return &slot->second;
}

edit_change
edit_session::with_instance (instance_id id) const
{
  const auto root = current ();
  if (find_instance (*root, id))
    return root;
  if (const auto *item = control (id))
    return insert_default (*root, *item);
  return std::unexpected (edit_error{ edit_problem::missing_instance, id });
}

std::optional<gesture>
edit_session::begin (instance_id target)
{
  if (active || !control (target))
    return {};
  preview = accepted ();
  active = gesture{ identity, target, ++sequence };
  return active;
}

edit_result
edit_session::update (gesture token, snapshot next)
{
  if (active != token)
    return edit_result::rejected;
  if (*next == **preview)
    return edit_result::unchanged;
  if (!admits (next))
    return edit_result::rejected;
  preview = next;
  return edit_result::changed;
}

edit_result
edit_session::finish (gesture token)
{
  if (active != token)
    return edit_result::rejected;
  const bool changed = **preview != *accepted ();
  if (changed)
    append (*preview);
  active.reset ();
  preview.reset ();
  return changed ? edit_result::changed : edit_result::unchanged;
}

edit_result
edit_session::cancel (gesture token)
{
  if (active != token)
    return edit_result::rejected;
  const bool changed = **preview != *accepted ();
  active.reset ();
  preview.reset ();
  return changed ? edit_result::changed : edit_result::unchanged;
}

edit_result
edit_session::select (const snapshot &revision, std::optional<std::size_t> row)
{
  if (active)
    return edit_result::rejected;
  if (!row)
    {
      if (revision == accepted ())
        return edit_result::unchanged;
      row = std::ranges::find (history, revision) - history.begin ();
    }
  if (*row >= history.size () || history[*row] != revision)
    return edit_result::rejected;
  if (*row == cursor)
    return edit_result::unchanged;
  // past the checkpoint, redo must follow the selected list
  if (applied < changes.size () && *row > changes[applied].at)
    branch ();
  cursor = *row;
  return edit_result::changed;
}

// retain real snapshots at the last change to each instance, including
// disabled ones. replaying individual fields can break layer and mask links
edit_result
edit_session::reshape (history_edit change)
{
  if (active)
    return edit_result::rejected;
  checkpoint next{};
  next.automatic = automatic;
  std::set<instance_id> seen;
  bool input = false, output = false, masks = false, order = false;
  const auto latest = [&] (std::size_t i)
    {
      const auto &a = *before (i), &b = *history[i];
      bool keep = i == cursor;
      if (a.color != b.color || a.working != b.working)
        keep |= !std::exchange (input, true);
      if (a.output != b.output || a.output_profile != b.output_profile)
        keep |= !std::exchange (output, true);
      if (a.masks != b.masks)
        keep |= !std::exchange (masks, true);
      if (a.stack.size () == b.stack.size ()
          && !std::ranges::equal (a.stack, b.stack, {}, &instance::id,
                                  &instance::id))
        keep |= !std::exchange (order, true);
      for (const auto &item : b.stack)
        if (const auto *old = find_instance (a, item.id); !old || *old != item)
          keep |= seen.insert (item.id).second;
      for (const auto &item : a.stack)
        if (!find_instance (b, item.id))
          keep |= seen.insert (item.id).second;
      return keep;
    };
  for (std::size_t i = cursor; i; --i)
    if (change == history_edit::truncate || latest (i))
      {
        next.history.push_back (history[i]);
        next.previous.push_back (before (i));
      }
  next.history.push_back (history.front ());
  if (next.history.size () == history.size ())
    return edit_result::unchanged;
  std::ranges::reverse (next.history);
  std::ranges::reverse (next.previous);
  next.cursor = next.history.size () - 1;
  return replace_history (std::move (next));
}

edit_result
edit_session::reset_history (reset_origin initial)
{
  if (active || initial.root->source != accepted ()->source
      || initial.root->input != accepted ()->input)
    return edit_result::rejected;
  if (history.size () == 1 && automatic == initial.automatic
      && *initial.root == *accepted ())
    return edit_result::unchanged;
  return replace_history ({ { initial.root }, {}, 0, 0, initial.automatic });
}

edit_result
edit_session::replace_history (checkpoint next)
{
  branch ();
  changes.push_back (std::move (next));
  exchange (changes[applied++]);
  return edit_result::changed;
}

void
edit_session::exchange (checkpoint &other)
{
  history.swap (other.history);
  previous.swap (other.previous);
  std::swap (cursor, other.cursor);
  std::swap (automatic, other.automatic);
  other.at = cursor;
}

bool
edit_session::undo ()
{
  if (active)
    return false;
  if (applied && cursor == changes[applied - 1].at)
    exchange (changes[--applied]);
  else if (cursor)
    --cursor;
  else
    return false;
  return true;
}

bool
edit_session::redo ()
{
  if (active)
    return false;
  if (applied < changes.size () && cursor == changes[applied].at)
    exchange (changes[applied++]);
  else if (cursor + 1 < history.size ())
    ++cursor;
  else
    return false;
  return true;
}
}
