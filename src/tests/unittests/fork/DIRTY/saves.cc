/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "control/edit_action.h"
#include "develop/session_store.h"
#include "tests/unittests/fork/support/profile.h"

#include <fstream>

using namespace dt;

int main()
{
  cases::profile paths;
  catalog_store store(paths.database);
  edit_events events;
  const auto original = paths.output / "frame";
  std::ofstream(original) << "frame";
  const auto version = import_source(store, events, original);
  auto doc = document_session::open(store, version);
  const auto id = doc.editor.id();
  edit_actions actions(doc.editor, events);
  const instance_id first{1};
  if(!doc.dirty() || actions.send(id, add_instance{{first, exposure{1}}}) != action_result::changed)
    return 1;
  const auto a = doc.capture_save();
  if(actions.send(id, set_exposure{first, exposure_field::ev, 2}) != action_result::changed)
    return 2;
  const auto b = doc.editor.current();
  const auto head = save_revision(store, events, a.expected, a.root, a.resources);
  if(!head || !doc.acknowledge(a, *head) || !doc.dirty() || doc.editor.current() != b) return 3;
  if(actions.send(id, undo{}) != action_result::changed || doc.dirty()) return 4;
  if(actions.send(id, redo{}) != action_result::changed || !doc.dirty()) return 5;

  auto competitor = document_session::open(store, version);
  if(competitor.dirty() || competitor.editor.undo() || *competitor.editor.current() != *a.root
     || competitor.acknowledge(a, *head)) return 6;
  auto other = *competitor.editor.current();
  std::get<exposure>(other.stack.front().params).ev = 3;
  competitor.editor.apply(other);
  int published = 0;
  auto watch = events.subscribe([&](const edit_event &event) {
    if(auto saved = std::get_if<saved_edit>(&event))
      if(competitor.version().head == saved->revision && !competitor.dirty()) ++published;
  });
  if(!competitor.save(store, events) || !competitor.save(store, events) || published != 1) return 7;
  if(doc.save(store, events) || !doc.dirty() || doc.editor.current() != b || published != 1) return 8;
  if(doc.acknowledge(a, *head) || doc.version().head != head) return 9;
  auto reopened = document_session::open(store, version);
  if(reopened.dirty() || *reopened.editor.current() != other || reopened.editor.undo()) return 10;
  const auto drag = reopened.editor.begin(first).value();
  reopened.editor.update(drag, *b);
  if(reopened.save(store, events) || !reopened.dirty() || reopened.capture_save().root != reopened.editor.accepted())
    return 11;
  reopened.editor.cancel(drag);
  if(reopened.dirty()) return 12;

  // publication may start a gesture even before its first value arrives
  reopened.editor.apply(*b);
  auto begin = events.subscribe([&](const edit_event &e) {
    if(std::holds_alternative<saved_edit>(e)) reopened.editor.begin(first);
  });
  if(reopened.save(store, events) || reopened.dirty() || !reopened.editor.dragging()) return 13;
  reopened.editor.cancel(reopened.editor.dragging().value());
  if(!reopened.save(store, events)) return 14;
}
