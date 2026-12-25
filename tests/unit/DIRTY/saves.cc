/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/catalog_facts.h"
#include "ops/exposure/settings.h"
#include "session/edit_action.h"
#include "session/session_store.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"

#include <fstream>

using namespace dt;

int
main ()
{
  cases::profile paths;
  catalog_store store (paths.database);
  edit_events events;
  const auto original = paths.output / "frame";
  std::ofstream (original) << "frame";
  const auto version = import_source (store, events, original);
  auto doc = document_session::open (store, version);
  const auto id = doc.editor.id ();
  edit_actions actions (doc.editor, events);
  const instance_id first{ 1 };
  if (!doc.dirty ()
      || actions.send (id, add_instance{ { first, exposure_settings{ 1 } } })
             != action_result::changed)
    return 1;
  const auto a = doc.capture_save ();
  if (actions.send (id, set_exposure{ first, exposure_field::ev, 2 })
      != action_result::changed)
    return 2;
  const auto b = doc.editor.current ();
  const auto stored = commit_save (store, a);
  if (!stored || !doc.acknowledge (a, *stored, events) || !doc.dirty ()
      || doc.editor.current () != b)
    return 3;
  const auto head = stored->head;
  if (actions.send (id, undo{}) != action_result::changed || doc.dirty ())
    return 4;
  if (actions.send (id, redo{}) != action_result::changed || !doc.dirty ())
    return 5;

  auto competitor = document_session::open (store, version);
  if (competitor.dirty () || competitor.editor.undo ()
      || *competitor.editor.current () != *a.root
      || competitor.acknowledge (a, *stored, events))
    return 6;
  auto other = *competitor.editor.current ();
  cases::set (other.stack.front ().params, &exposure_settings::ev, 3);
  competitor.editor.apply (cases::valid (other));
  int published = 0;
  auto watch = events.subscribe (
      [&] (const edit_event &event)
        {
          if (auto saved = std::get_if<saved_edit> (&event))
            if (competitor.version ().head == saved->revision
                && !competitor.dirty ())
              ++published;
        });
  if (!competitor.save (store, events) || !competitor.save (store, events)
      || published != 1)
    return 7;
  if (doc.save (store, events) || !doc.dirty () || doc.editor.current () != b
      || published != 1)
    return 8;
  if (doc.acknowledge (a, *stored, events) || doc.version ().head != head)
    return 9;
  auto reopened = document_session::open (store, version);
  if (reopened.dirty () || *reopened.editor.current () != other
      || reopened.editor.undo ())
    return 10;
  const auto drag = reopened.editor.begin (first).value ();
  reopened.editor.update (drag, b);
  if (reopened.save (store, events) || !reopened.dirty ()
      || reopened.capture_save ().root != reopened.editor.accepted ())
    return 11;
  reopened.editor.cancel (drag);
  if (reopened.dirty ())
    return 12;

  // publication may start a gesture even before its first value arrives
  reopened.editor.apply (b);
  auto begin = events.subscribe (
      [&] (const edit_event &e)
        {
          if (std::holds_alternative<saved_edit> (e))
            reopened.editor.begin (first);
        });
  if (reopened.save (store, events) || reopened.dirty ()
      || !reopened.editor.dragging ())
    return 13;
  reopened.editor.cancel (reopened.editor.dragging ().value ());
  if (!reopened.save (store, events))
    return 14;
  begin.reset ();

  // an edit whose version changed elsewhere is stored beside it, with its
  // facts
  change_facts (store, events, std::array{ version }, { .rating = 3 });
  auto stale = document_session::open (store, version);
  auto rival = document_session::open (store, version);
  rival.editor.apply (cases::valid (other));
  if (!rival.save (store, events))
    return 15;
  auto mine = *stale.editor.current ();
  cases::set (mine.stack.front ().params, &exposure_settings::ev, -1);
  stale.editor.apply (cases::valid (mine));
  const auto lost = stale.capture_save ();
  if (commit_save (store, lost))
    return 16;
  const auto apart = save_apart (store, lost).value ();
  if (apart.id == version || !stale.acknowledge (lost, apart, events)
      || stale.dirty () || stale.version ().id != apart.id
      || read_facts (store, apart.id).rating != 3
      || find_version (store, version)->head != rival.version ().head)
    return 17;
  if (*document_session::open (store, apart.id).editor.current () != mine
      || !stale.save (store, events))
    return 18;
  // a save never brings back a removed one
  auto gone = document_session::open (store, version);
  gone.editor.apply (cases::valid (mine));
  if (!remove_version (store, events, version)
      || save_apart (store, gone.capture_save ())
      || find_version (store, version))
    return 19;
  gone.abandon ();
  if (gone.dirty () || !gone.save (store, events))
    return 20;
}
