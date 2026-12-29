/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/prepare_import.h"
#include "tests/unit/AUTOMATE/fixture.h"

using namespace dt;
using namespace dt::cases;
namespace fs = std::filesystem;

int
main ()
{
  profile paths;
  headless ();
  catalog_store store (paths.database);
  edit_events events;
  work_queue workers (2);
  const auto source = paths.home / "original.tif";
  write_flat (source, .25f);
  const auto id
      = import_photos (store, events, std::array{ prepare_import (source) })
            .front ();
  auto document = document_session::open (store, id);
  auto &editor = document.editor;
  edit_actions actions (editor, events);
  automation::command_service commands (
      store, events, workers,
      { .live = [&] (version_id asked)
          {
            check (asked == id);
            return std::optional (
                automation::live_document{ document, actions });
          } });
  const auto exported
      = [&] { return read_activity (store, id).exported.has_value (); };
  const auto file = paths.output / "result.pfm";
  const record request{ { "images", list{ id.value } },
                        { "out_path", file.string () } };
  const auto deliver = [&] { return commands.run ("export_images", request); };
  const auto guarded = [&] (revision_id revision)
    { return record{ { "id", id.value }, { "revision", revision.value } }; };
  const auto conflict = [&] (revision_id revision)
    {
      const auto result = commands.run (
          "export_images", { { "images", list{ guarded (revision) } },
                             { "out_path", file.string () } });
      check (result.status == outcome::conflict,
             automation::write_json (result.body));
      check (!fs::exists (file) && !exported ());
    };
  auto read_only = catalog_store::read_only (paths.database);
  automation::command_service reader (read_only, events, workers,
                                      { .read_only = true });
  check (reader.run ("export_images", request).status == outcome::invalid);
  check (!exported () && !fs::exists (file));

  const auto op = editor.next_instance ().value ();
  check (actions.send (editor.id (),
                       add_default{ { op, exposure_settings{ 1 } } })
             == action_result::changed
         && document.save (store, events));
  const auto drag
      = actions.begin (editor.id (), op, exposure_field::ev).value ();
  check (actions.send (editor.id (),
                       set_exposure{ op, exposure_field::ev, 2, drag })
         == action_result::changed);
  commands.add_destination ({ "local", false,
                              [] (const automation::delivered_file &item)
                                {
                                  check (fs::exists (item.output.path));
                                  return handoff_status::unknown;
                                } });
  const auto handoff = [&] (const std::string &key, const value &target)
    {
      const auto pending
          = commands.run ("export_images", { { "images", list{ target } },
                                             { "destination", "local" },
                                             { "format", "pfm" },
                                             { "key", key } });
      check (pending.status == outcome::unknown && !exported ());
      return find_handoff (store, key + "/" + std::to_string (id.value))
          .value ()
          .request.revision;
    };
  const auto saved = document.version ().head.value ();
  check (handoff ("preview", guarded (saved)) == saved);
  check (actions.send (editor.id (), end_drag{ drag })
         == action_result::changed);
  check (!handoff ("unsaved", id.value));
  conflict (saved);

  {
    auto other = catalog_store::existing (paths.database);
    const catalog_write lock (other);
    const auto result = deliver ();
    check (result.status == outcome::failed && !result.message.empty ());
    check (text (at (at (at (result.body, "items"), 0), "file"))
           == "delivered");
    const auto input = pinned_source::read (file).value ();
    const auto pixels
        = decode_source (input, decode_quality::full, DT_COLORSPACE_LIN_REC709)
              .rgb ();
    check (std::abs (pixels (0, 0, 0) - 1) < 1e-5f && !exported ());
  }
  const auto existing = done (deliver ()).body;
  check (text (at (at (at (existing, "items"), 0), "file")) == "skipped"
         && !exported ());
  fs::remove (file);

  check (actions.send (editor.id (), undo{}) == action_result::changed);
  check (!document.unsaved ());
  auto other = catalog_store::existing (paths.database);
  edit_events external;
  automation::command_service writer (other, external, workers);
  done (writer.run ("reset_history", { { "images", list{ id.value } } }));
  const auto winner = find_version (store, id)->head.value ();
  check (winner != document.version ().head);
  conflict (winner);

  workers.close ();
  check (deliver ().status == outcome::canceled);
  check (!exported () && !fs::exists (file));
}
