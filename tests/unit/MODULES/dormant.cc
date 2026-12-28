/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/edit_action.h"
#include "tests/unit/support/edits.h"

using namespace dt;
using enum action_result;

int
main ()
{
  edit_session editor (cases::valid ());
  edit_events events;
  edit_actions actions (editor, events);
  const auto send = [&] (edit_command command)
    { return actions.send (editor.id (), std::move (command)); };
  const auto start = editor.current ();
  const auto exposure = editor.prepare (exposure_settings{}).value ();
  const auto contrast = editor.prepare (defaults ("colorcontrast")).value ();
  if (exposure == contrast || editor.prepare (defaults ("rawprepare"))
      || !editor.untouched () || editor.current () != start
      || editor.control (exposure)->enabled)
    return 1;
  const auto at = [&] (float v)
    {
      return send (
          set_exposure{ exposure, exposure_field::ev, v, editor.dragging () });
    };
  for (bool cancel : { true, false })
    {
      auto token = actions.begin (editor.id (), exposure, exposure_field::ev);
      if (!token || at (0) != action_result::unchanged
          || editor.current () != start || at (1) != changed
          || at (2) != changed || editor.accepted () != start
          || editor.current ()->stack.size () != 1
          || !editor.current ()->stack.front ().enabled
          || send (end_drag{ *token, cancel }) != changed)
        return 2;
      if (cancel && (!editor.untouched () || editor.current () != start))
        return 3;
    }
  if (editor.revisions ().size () != 2
      || editor.control (exposure)->params != exposure_settings{ 2 }
      || send (undo{}) != changed || editor.current () != start)
    return 4;
  auto values = defaults ("colorcontrast");
  if (send (replace_settings{ contrast, values }) != action_result::unchanged
      || send (set_enabled{ contrast, false }) != action_result::unchanged)
    return 5;
  values.fields.begin ()->second = 0.5f;
  if (send (replace_settings{ contrast, values }) != changed
      || *editor.control (contrast) != instance{ contrast, values }
      || send (undo{}) != changed || editor.current () != start)
    return 6;
  editor.discard (contrast);
  if (editor.control (contrast)
      || send (set_enabled{ contrast, true }) != rejected)
    return 7;
  if (auto result = activate_operation (editor, exposure_settings{ 1 });
      !result || result->id == exposure || send (result->change) != changed
      || editor.control (exposure)
      || send (set_enabled{ exposure, true }) != rejected)
    return 8;
}
