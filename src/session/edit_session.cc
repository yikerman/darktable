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

edit_session::edit_session (edit initial)
    : identity (_next_session ()),
      history{ std::make_shared<const edit> (std::move (initial)) }
{
}

void
edit_session::initialize (edit initial)
{
  if (active || history.size () != 1 || !accepted ()->stack.empty ()
      || initial.source != accepted ()->source)
    throw std::logic_error ("cannot replace an active session");
  history.front () = std::make_shared<const edit> (std::move (initial));
}

void
edit_session::append (snapshot next)
{
  history.resize (cursor + 1);
  history.push_back (std::move (next));
  ++cursor;
}

edit_result
edit_session::apply (edit next)
{
  if (active)
    return edit_result::rejected;
  if (next == *accepted ())
    return edit_result::unchanged;
  append (std::make_shared<const edit> (std::move (next)));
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
edit_session::update (gesture token, edit next)
{
  if (active != token)
    return edit_result::rejected;
  if (next == *preview)
    return edit_result::unchanged;
  preview = std::make_shared<const edit> (std::move (next));
  return edit_result::changed;
}

edit_result
edit_session::finish (gesture token)
{
  if (active != token)
    return edit_result::rejected;
  const bool changed = *preview != *accepted ();
  if (changed)
    append (preview);
  active.reset ();
  preview.reset ();
  return changed ? edit_result::changed : edit_result::unchanged;
}

edit_result
edit_session::cancel (gesture token)
{
  if (active != token)
    return edit_result::rejected;
  const bool changed = *preview != *accepted ();
  active.reset ();
  preview.reset ();
  return changed ? edit_result::changed : edit_result::unchanged;
}

edit_result
edit_session::select (const snapshot &revision)
{
  if (active)
    return edit_result::rejected;
  if (revision == accepted ())
    return edit_result::unchanged;
  const auto item = std::ranges::find (history, revision);
  if (item == history.end ())
    return edit_result::rejected;
  cursor = item - history.begin ();
  return edit_result::changed;
}

bool
edit_session::undo ()
{
  if (active || cursor == 0)
    return false;
  --cursor;
  return true;
}

bool
edit_session::redo ()
{
  if (active || cursor + 1 == history.size ())
    return false;
  ++cursor;
  return true;
}
}
