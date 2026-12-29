/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/retention.h"
#include "library.h"
#include "session/edit_switch.h"
#include "tests/unit/AUTOMATE/fixture.h"

#include <semaphore>

using namespace dt;
using namespace dt::cases;
using namespace dt::cases::library;
using automation::command_service;

namespace
{
record
_output (const list &ids, const fs::path &folder)
{
  fs::create_directory (folder);
  return { { "images", ids },
           { "format", "pfm" },
           { "pattern", "{version}" },
           { "out_dir", folder.string () } };
}

void
_delivery (const reply &r, const album &photos, bool offline = false)
{
  check (r.status == (offline ? outcome::failed : outcome::completed),
         r.message);
  const auto &items = *at (r.body, "items").as<list> ();
  const auto ids = photos.copies ();
  check (items.size () == ids.size ());
  for (std::size_t i = 0; i < ids.size (); ++i)
    {
      const auto &entry = items[i];
      const auto id = ids[i];
      check (integer (at (entry, "image")) == id.value);
      check (fs::path (text (at (entry, "path"))).filename ()
             == std::to_string (id.value) + ".pfm");
      check (text (at (entry, "file"))
             == (offline && id == photos.a.copy ? "failed" : "delivered"));
    }
}

void
_edit (catalog_store &store, edit_events &events, work_queue &workers,
       const album &photos, const fs::path &output)
{
  std::counting_semaphore<> wake (0);
  edit_switch active (store, events, workers, [&] { wake.release (); });
  const auto settle = [&]
    {
      while (active.requested () || active.saving ())
        {
          check (wake.try_acquire_for (std::chrono::seconds (5)));
          active.poll_save ();
          active.poll_open ();
        }
    };
  const auto a = photos.a.copy, b = photos.b.copy;
  active.request (a);
  settle ();
  command_service commands (
      store, events, workers,
      { .live = [&] (version_id id) -> std::optional<automation::live_document>
          {
            const auto current = active.current ();
            if (current && current->document.version ().id == id)
              return automation::live_document{ current->document,
                                                current->actions };
            return {};
          } });
  const auto first = active.current ();
  auto &editor = first->document.editor;
  const auto before = editor.accepted ();
  const auto id = before->stack.at (0).id;
  const auto count = editor.revisions ().size ();
  const auto ev = [&] (int value)
    {
      return record{ { "instance", id.value },
                     { "fields", record{ { "ev", value } } } };
    };
  const auto apply = [&] (int value)
    {
      return commands.run (
          "change_edit",
          { { "image", a.value }, { "changes", list{ ev (0), ev (value) } } });
    };
  check (apply (99).status == outcome::invalid && editor.current () == before);
  done (apply (2));
  const auto accepted = editor.accepted ();
  check (editor.revisions ().size () == count + 1);
  check (first->actions.send (editor.id (), undo{}) == action_result::changed
         && editor.accepted () == before);
  check (first->actions.send (editor.id (), redo{}) == action_result::changed
         && editor.accepted () == accepted);
  photos.expect (store, 4, 5, 2);

  const auto drag
      = first->actions.begin (editor.id (), id, exposure_field::ev).value ();
  check (first->actions.send (editor.id (),
                              set_exposure{ id, exposure_field::ev, 3, drag })
         == action_result::changed);
  check (apply (1).status == outcome::conflict
         && editor.current () != accepted);
  const auto stats
      = done (commands.run ("image_stats", { { "photo", a.value } })).body;
  const auto peak
      = *at (at (at (stats, "channels"), "red"), "max").as<double> ();
  check (std::abs (peak - (1.055 * std::pow (.5625, 1 / 2.4) - .055)) < 1e-4);

  const auto folder = output / "in-flight";
  std::optional<reply> report;
  edit_events::subscription receiver;
  receiver = events.subscribe (
      [&] (const edit_event &event)
        {
          if (const auto *published = std::get_if<catalog_change> (&event))
            {
              check (published->versions == photos.copies ());
              commands.submit (
                  "get_image", { { "image", a.value } },
                  [&] (const reply &image)
                    {
                      check (!events.publishing () && report.has_value ());
                      check (integer (at (done (image).body, "rating")) == 4);
                      receiver.reset ();
                    });
              check (receiver && !report);
            }
        });
  commands.submit ("export_images", _output ({ a.value, b.value }, folder),
                   [&] (const reply &r) { report = r; });
  active.request (b);
  check (!editor.dragging () && editor.current () == accepted
         && editor.revisions ().size () == count + 1);
  settle ();
  const auto second = active.current ();
  check (second->document.version ().id == b
         && second->document.editor.untouched ());
  check (second->actions.send (editor.id (), end_drag{ drag })
         == action_result::rejected);
  while (commands.poll ())
    std::this_thread::yield ();
  check (!receiver);
  _delivery (report.value (), photos);
  photos.delivered (store, folder);
}

album
_workflow (const profile &paths, const originals &files)
{
  catalog_store store (paths.database);
  edit_events events;
  work_queue workers (2);
  command_service commands (store, events, workers);
  const auto imported
      = done (commands.run ("import_images",
                            { { "paths", list{ files.a.string (),
                                               files.b.string () } } }))
            .body;
  const auto &originals = *at (imported, "images").as<list> ();
  check (originals.size () == 2);
  list copies;
  for (const auto &id : originals)
    copies.push_back (at (
        done (commands.run ("duplicate_version", { { "image", id } })).body,
        "id"));
  album photos (store, files);
  const auto a = photos.a.copy.value, b = photos.b.copy.value;
  check (originals
             == list{ photos.a.original.id.value, photos.b.original.id.value }
         && copies == list{ a, b });
  const auto rated = done (commands.run ("set_rating", { { "images", copies },
                                                         { "rating", 4 } }))
                         .body;
  check (at (rated, "changed") == value (copies));
  done (commands.run ("set_rating",
                      { { "images", list{ b } }, { "rating", 5 } }));
  photos.expect (store, 4, 5);
  const auto filtered
      = done (commands.run ("list_images", { { "rating", 4 } })).body;
  list selected;
  for (const auto &image : *at (filtered, "images").as<list> ())
    selected.push_back (at (image, "id"));
  check (selected == copies);
  const auto &stale = *at (filtered, "images").as<list> ();
  const auto applied
      = done (commands.run ("apply_style",
                            { { "name", style }, { "images", selected } }))
            .body;
  check (at (applied, "refused") == value (list{}));
  check (commands.run ("set_rating", { { "images", stale }, { "rating", 0 } })
             .status
         == outcome::conflict);
  photos.expect (store, 4, 5, 1);
  done (commands.run ("delete_style", { { "name", style } }));

  _edit (store, events, workers, photos, paths.output);
  const auto folder = paths.output / "selected";
  const auto request = _output (selected, folder);
  _delivery (commands.run ("export_images", request), photos);
  photos.delivered (store, folder);
  const auto last = read_activity (store, photos.a.copy).exported;
  std::vector<version_id> published;
  const auto notice = events.subscribe (
      [&] (const edit_event &event)
        {
          published.append_range (std::get<catalog_change> (event).versions);
        });
  const auto skipped = done (commands.run ("export_images", request)).body;
  check (published.empty ());
  for (const auto &item : *at (skipped, "items").as<list> ())
    check (text (at (item, "file")) == "skipped");
  fs::rename (files.a, files.away);
  photos.offline (store, files);
  const auto partial = paths.output / "partial";
  _delivery (commands.run ("export_images", _output (selected, partial)),
             photos, true);
  photos.delivered (store, partial, false);
  check (published == std::vector{ photos.b.copy }
         && read_activity (store, photos.a.copy).exported == last);
  return photos;
}
}

int
main ()
{
  const profile paths;
  headless ();
  const originals files (paths);
  const auto photos = _workflow (paths, files);
  collect_unreachable (paths.database, {});
  auto store = catalog_store::existing (paths.database);
  photos.offline (store, files);
  edit_events events;
  work_queue workers (2);
  command_service commands (store, events, workers);
  const auto a = photos.a.copy.value, b = photos.b.copy.value;
  check (commands.run ("render", { { "photo", a } }).status
         == outcome::failed);
  fs::rename (files.away, files.a);
  check (missing_originals (store).empty ());
  const auto folder = paths.output / "restored";
  _delivery (commands.run ("export_images", _output ({ a, b }, folder)),
             photos);
  photos.delivered (store, folder);
}
