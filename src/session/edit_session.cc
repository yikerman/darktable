/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/edit_session.h"

#include <algorithm>
#include <atomic>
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
edit_session::initialize (snapshot initial)
{
  if (!untouched () || !accepted ()->stack.empty ()
      || initial->source != accepted ()->source)
    throw std::logic_error ("cannot replace an active session");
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
  append (next);
  return edit_result::changed;
}

std::optional<gesture>
edit_session::begin (instance_id target)
{
  const auto &stack = history[cursor]->stack;
  if (active
      || std::ranges::find (stack, target, &instance::id) == stack.end ())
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
