/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/catalog_schema/sql.h"
#include "ops/exposure/settings.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/automation.hpp"

using namespace dt;
using namespace dt::cases;
using namespace dt::automation;

namespace
{
constexpr instance_id light{ 1 };

version_id
_photo (catalog_store &store, edit_events &events,
        const std::filesystem::path &path, int orientation)
{
  write_chart (path, orientation);
  const auto id = import_source (store, events, path);
  auto doc = document_session::open (store, id);
  auto image = *doc.editor.current ();
  image.stack = { { light, exposure_settings{} } };
  doc.editor.apply (valid (image));
  check (doc.save (store, events));
  return id;
}

struct client
{
  desk &owner;
  gtk::wakeup pump{ [this] { service.poll (); } };
  command_service service{
    owner.store (),
    owner.events (),
    owner.workers (),
    { .live = [this] (version_id id)
        { return script_document (owner.editor (), id, pump.remote ()); },
      .wake = pump.remote () }
  };

  auto
  request (version_id id, float ev, std::optional<revision_id> before = {})
  {
    auto answer = std::make_shared<std::optional<reply>> ();
    value target = id.value;
    if (before)
      target = record{ { "id", id.value }, { "revision", before->value } };
    service.submit (
        "change_edit",
        { { "image", target },
          { "changes",
            list{ record{ { "instance", light.value },
                          { "fields", record{ { "ev", ev } } } } } } },
        [answer] (const reply &r)
          {
            check (!*answer);
            *answer = r;
          });
    return answer;
  }

  void
  change (float ev)
  {
    auto active = owner.editor ()->current ();
    check (active->actions.send (
               active->document.editor.id (),
               replace_settings{ light, exposure_settings{ ev } })
           == action_result::changed);
    check (owner.editor ()->save () && owner.editor ()->saving ());
  }

  float
  stored (version_id id) const
  {
    const auto doc = read_document (owner.store (), id);
    return doc.root->stack.front ().params.as<exposure_settings> ().ev;
  }
};

void
_run (GtkApplication *app, const profile &paths)
{
  version_id id, next;
  {
    catalog_store db (paths.database);
    edit_events events;
    id = _photo (db, events, paths.home / "first.tif", 1);
    next = _photo (db, events, paths.home / "other.tif", 6);
  }
  check (id != next);
  desktop host (app, paths.database);
  client scripts{ host };
  const auto open = [&] (version_id photo)
    {
      check (host.open (photo));
      wait ([&] { return !host.busy () && host.editor ()->current (); });
    };
  open (id);
  auto active = host.editor ()->current ();
  const auto source = active->document.version ().source;
  const auto copies = source_versions (host.store (), source);
  // a blocked writer must not put GTK in a second transaction
  std::shared_ptr<std::optional<reply>> pending, guarded;
  {
    catalog_store blocker (paths.database);
    catalog_write hold (blocker);
    const auto before = active->document.version ().head;
    scripts.change (1);
    pending = scripts.request (id, 2);
    guarded = scripts.request (id, 3, before);
    check (!*pending && !*guarded && host.editor ()->saving ());
  }
  wait ([&] { return *pending && *guarded; });
  check ((*pending)->status == outcome::completed
         && (*guarded)->status == outcome::conflict);
  check (scripts.stored (id) == 2 && !active->document.dirty ()
         && source_versions (host.store (), source) == copies);
  check (host.run ("undo"));
  check (active->document.editor.current ()
             ->stack.front ()
             .params.as<exposure_settings> ()
             .ev
         == 1);
  check (host.run ("redo"));

  scripts.change (3);
  pending = scripts.request (id, 4);
  scripts.service.cancel ();
  wait ([&] { return pending->has_value (); });
  check ((*pending)->status == outcome::canceled && scripts.stored (id) == 3);

  scripts.change (4);
  pending = scripts.request (id, 5);
  check (host.open (next));
  const auto arriving = scripts.request (next, 6);
  wait ([&] { return *pending && *arriving && !host.busy (); });
  check ((*pending)->status == outcome::conflict
         && (*arriving)->status == outcome::conflict);
  check (scripts.stored (id) == 4 && scripts.stored (next) == 0);

  open (id);
  auto &db = host.store ();
  const auto run = [&] (const char *sql)
    {
      catalog_write tx (db);
      statement (tx, sql).run ();
      tx.commit ();
    };
  run ("CREATE TRIGGER failed BEFORE INSERT ON revisions BEGIN "
       "SELECT RAISE(ABORT, 'cannot write'); END");
  pending = scripts.request (id, 5);
  wait ([&] { return pending->has_value (); });
  check ((*pending)->status == outcome::failed
         && (*pending)->message.contains ("cannot write")
         && host.editor ()->current ()->document.unsaved ()
         && scripts.stored (id) == 4);
  run ("DROP TRIGGER failed");
  check (host.editor ()->save ());
  wait ([&] { return !host.editor ()->saving (); });
  check (scripts.stored (id) == 5);

  // another writer wins after command validation, before the editor saves
  auto rival = document_session::open (db, id);
  auto edit = *rival.editor.current ();
  edit.stack.front ().enabled = false;
  rival.editor.apply (valid (edit));
  bool won = false;
  auto race = host.events ().subscribe (
      [&] (const edit_event &event)
        {
          if (!won && std::holds_alternative<live_edit> (event))
            {
              won = true;
              check (rival.save (db, host.events ()));
            }
        });
  pending = scripts.request (id, 6);
  wait ([&] { return pending->has_value (); });
  check (won && (*pending)->status == outcome::conflict);
  const auto branch = host.editor ()->current ()->document.version ().id;
  check (branch != id && scripts.stored (branch) == 6
         && !read_document (db, id).root->stack.front ().enabled);
  check (source_versions (db, source).size () == copies.size () + 1);
  bool closed = false;
  host.leave ([&] { closed = true; });
  wait ([&] { return closed; });
}
}

int
main ()
{
  profile paths;
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.writer", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  _run (app, paths);
}
