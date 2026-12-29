/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/AUTOMATE/fixture.h"

#include <limits>

using namespace dt;
using namespace dt::cases;

int
main ()
{
  profile paths;
  headless ();
  catalog_store store (paths.database);
  edit_events events;
  work_queue workers (2);
  const auto file = paths.home / "original.tif";
  write_flat (file, .25f);
  const auto id = import_source (store, events, file);
  auto document = document_session::open (store, id);
  auto &editor = document.editor;
  edit_actions actions (editor, events);
  automation::command_service service (
      store, events, workers,
      { .live = [&] (version_id asked)
          {
            check (asked == id);
            return std::optional (
                automation::live_document{ document, actions });
          } });
  const auto change = [&] (list steps)
    {
      return service.run ("change_edit", { { "image", id.value },
                                           { "changes", std::move (steps) } });
    };
  const record add{ { "operation", "exposure" },
                    { "fields", record{ { "ev", 1 } } } };
  const auto dormant = editor.prepare (exposure_settings{}).value ();
  const auto start = editor.accepted ();
  const auto next = editor.next_instance ().value ();
  int previews = 0, saves = 0;
  const auto listener = events.subscribe (
      [&] (const edit_event &event)
        {
          if (std::holds_alternative<live_edit> (event))
            ++previews;
          if (std::holds_alternative<saved_edit> (event))
            ++saves;
        });
  done (change ({ add, add }));
  check (previews == 1 && saves == 1 && editor.revisions ().size () == 2);
  const auto pair = editor.accepted ();
  check (pair->stack.size () == 2 && pair->stack.front ().id == next);
  check (!editor.control (dormant));
  const auto send = [&] (edit_command action)
    {
      check (actions.send (editor.id (), std::move (action))
             == action_result::changed);
    };
  send (undo{});
  check (editor.current () == start);
  check (editor.control (dormant) && !editor.control (dormant)->enabled);
  send (redo{});
  check (editor.current () == pair);
  send (undo{});
  const auto fresh = editor.next_instance ().value ();
  done (change ({ add }));
  check (editor.current ()->stack.at (0).id == fresh
         && fresh > pair->stack.back ().id);

  send (add_default{ { { std::numeric_limits<std::int64_t>::max () },
                       exposure_settings{ 1 } } });
  send (undo{});
  const auto head = document.version ().head;
  const auto before = editor.accepted ();
  check (change ({ add }).status == outcome::invalid);
  check (editor.accepted () == before
         && find_version (store, id)->head == head);
}
