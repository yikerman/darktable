/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/edit_action.h"
#include "tests/unit/support/edits.h"

#include <cstdlib>
#include <iostream>
#include <source_location>

using namespace dt;

static void
_check (bool condition,
        std::source_location where = std::source_location::current ())
{
  if (!condition)
    {
      std::cerr << "failed at line " << where.line () << "\n";
      std::abort ();
    }
}

int
main ()
{
  constexpr instance_id a{ 7 }, b{ 9 };
  constexpr mask_id m{ 2 };
  const auto opening
      = cases::valid ({ .stack = { { a, exposure_settings{}, true, m },
                                   { b, exposure_settings{}, true, m } },
                        .masks = { { m, { a, .5f } } },
                        .output_profile = {} });
  edit_session editor (opening);
  edit_events events;
  edit_actions actions (editor, events);
  int live = 0, lists = 0;
  auto subscription = events.subscribe ([&] (const edit_event &) { ++live; });
  actions.history_changed = [&] { ++lists; };
  using enum action_result;
  const auto send
      = [&] (edit_command cmd, action_result expected = changed,
             std::source_location where = std::source_location::current ())
    {
      _check (actions.send (editor.id (), std::move (cmd)) == expected, where);
      return editor.accepted ();
    };
  const auto ev = [&] (float value)
    { return send (replace_settings{ a, exposure_settings{ value } }); };
  const auto expect
      = [&] (const auto &selected, std::initializer_list<valid_edit> rows)
    {
      _check (editor.accepted () == selected);
      _check (std::ranges::equal (editor.revisions (), rows));
    };

  _check (editor.untouched ());
  send (history_edit::compress, unchanged);
  const auto one = ev (1);
  const auto off = send (set_enabled{ b, false });
  const auto two = ev (2);
  const auto three = ev (3);
  const auto drag
      = actions.begin (editor.id (), a, exposure_field::ev).value ();
  send (set_exposure{ a, exposure_field::ev, 5, drag });
  send (history_edit::compress, rejected);
  send (history_edit::truncate, rejected);
  send (end_drag{ drag });
  const auto five = editor.accepted ();
  _check (live == 5 && lists == 5);
  send (history_edit::compress);
  expect (five, { opening, off, five });
  _check (editor.before (1) == one && editor.before (2) == three);
  _check (!five->stack.back ().enabled && five->masks == opening->masks);
  send (history_edit::compress, unchanged);
  send (undo{});
  expect (five, { opening, one, off, two, three, five });
  send (redo{});
  expect (five, { opening, off, five });
  _check (live == 5 && lists == 8);

  send (select_revision{ opening });
  send (history_edit::truncate);
  expect (opening, { opening });
  send (undo{});
  expect (opening, { opening, off, five });
  send (select_revision{ five });
  send (undo{});
  expect (five, { opening, one, off, two, three, five });
  send (redo{});
  const auto six = ev (6);
  send (undo{});
  send (undo{});
  expect (five, { opening, one, off, two, three, five });
  send (undo{});
  _check (editor.accepted () == three);
  send (redo{});
  send (redo{});
  send (redo{});
  expect (six, { opening, off, five, six });
  send (select_revision{ off });
  send (history_edit::truncate);
  expect (off, { opening, off });
  send (undo{});
  expect (off, { opening, off, five, six });
  send (redo{});
  expect (off, { opening, off });
  send (undo{});
  const auto branch = ev (-1);
  expect (branch, { opening, off, branch });
  send (redo{}, rejected);
  send (undo{});
  send (undo{});
  send (history_edit::truncate);
  expect (opening, { opening });
  _check (!editor.untouched ());
  send (undo{});
  expect (opening, { opening, off, branch });
  send (select_revision{ branch });
  const auto last = ev (-2);
  send (history_edit::compress);
  expect (last, { opening, off, last });
  send (undo{});
  const auto fresh = ev (-3);
  send (redo{}, rejected);
  expect (fresh, { opening, off, branch, last, fresh });
  send (apply_revision{ fresh, opening });
  _check (editor.selected () == 5);
  send (select_revision{ opening, 0 });
  _check (editor.selected () == 0);
  send (select_revision{ opening, 1 }, rejected);
  send (select_revision{ opening, 5 });
  _check (editor.selected () == 5);

  send (discard_history{ opening, { opening, true } });
  const auto start = ev (1);
  const auto prior = ev (2);
  const auto kept = ev (3);
  send (history_edit::compress);
  send (apply_revision{ kept, opening });
  const auto equal = ev (3);
  _check (kept != equal && *kept == *equal);
  for (const auto &change :
       { edit_command{ history_edit::truncate },
         edit_command{ history_edit::compress },
         edit_command{ discard_history{ opening, { opening, false } } } })
    {
      send (select_revision{ opening, 2 });
      send (change);
      const auto count = editor.revisions ().size ();
      const auto initial = editor.initial_after_reset ();
      send (undo{});
      send (select_revision{ kept, 3 }, rejected);
      send (select_revision{ equal, 4 }, rejected);
      send (select_revision{ opening, 2 }, unchanged);
      const auto cancel = actions.begin (editor.id (), a).value ();
      send (replace_settings{ a, exposure_settings{ 4 }, cancel });
      send (select_revision{ equal, 3 }, rejected);
      send (end_drag{ cancel, true });
      send (redo{});
      _check (editor.revisions ().size () == count
              && editor.initial_after_reset () == initial);

      // the older compression and both redos still apply from row one
      send (undo{});
      send (select_revision{ kept, 1 });
      send (undo{});
      expect (kept, { opening, start, prior, kept });
      send (redo{});
      _check (send (redo{}) == opening && editor.selected () == 2);
      send (redo{});
      _check (editor.revisions ().size () == count
              && editor.initial_after_reset () == initial);

      send (undo{});
      send (select_revision{ equal, 3 });
      _check (send (undo{}) == opening && editor.selected () == 2);
      send (redo{});
      expect (equal, { opening, kept, opening, equal });
      _check (editor.selected () == 3 && editor.before (1) == prior
              && editor.before (2) == kept && editor.before (3) == opening
              && editor.initial_after_reset ()
                     == reset_origin{ opening, true });
    }
}
