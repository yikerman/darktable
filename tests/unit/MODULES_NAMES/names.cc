/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/edit_presets.h"
#include "catalog/style_file.h"
#include "ops/scalepixels/settings.h"
#include "session/edit_action.h"
#include "session/session_store.h"
#include "tests/unit/RECORDS/state.h"
#include "tests/unit/support/edits.h"

#include <fstream>

using namespace dt;
using cases::check;
using enum action_result;

namespace
{
constexpr instance_id first{ 1 }, second{ 2 };

void
_history (const cases::profile &paths, catalog_store &store)
{
  edit_events events;
  const auto path = paths.output / "original";
  std::ofstream (path) << "frame";
  const auto photo = import_source (store, events, path);
  auto doc = document_session::open (store, photo);
  auto &editor = doc.editor;
  edit_actions actions (editor, events);
  const auto id = editor.id ();
  auto initial = *editor.current ();
  initial.stack
      = { { first, exposure_settings{} }, { second, exposure_settings{} } };
  const auto start = checked (rename_instance (initial, first, "sky"));
  check (actions.send (id, apply_revision{ editor.current (), start })
         == changed);
  const partial_settings sky{ exposure_settings{ 1 }, { "ev" } };
  save_preset (store, "sky", sky);
  const auto apply = [&] (instance_id target)
    {
      const auto before = editor.current ();
      const auto values = checked (apply_preset (*before, target, sky));
      const auto after = checked (name_preset (values, target, " sky ", true));
      return actions.send (id, apply_revision{ before, after });
    };
  check (apply (first) == changed);
  const auto before = editor.current ();
  check (apply (second) == changed);
  const auto pair = editor.current ();
  check (pair->stack.front ().name == "sky"
         && pair->stack.back ().name == "sky");
  check (apply (second) == action_result::unchanged
         && editor.revisions ().size () == 4);
  check (actions.send (id, undo{}) == changed && editor.current () == before);
  check (actions.send (id, redo{}) == changed && editor.current () == pair);
  for (const auto target : { first, second })
    check (
        actions.send (id, replace_settings{ target, exposure_settings{ 2 } })
        == changed);
  check (doc.save (store, events));
  auto reopened = document_session::open (store, photo);
  const auto root = reopened.editor.current ();
  check (*root == *editor.current ());
  check (checked (name_preset (root, first, "dawn", true)) == root);
  check (checked (name_preset (root, second, "dawn", false)) == root);
  const auto updated = checked (name_preset (root, second, "dawn", true));
  check (updated->stack.back ().name == "dawn");
  const auto cleared = checked (rename_instance (*root, first, ""));
  check (
      checked (name_preset (cleared, first, "dawn", true))->stack.front ().name
      == "dawn");
  const auto parts = checked (detach (root));
  const auto again = decode_fragment (encode_fragment (parts));
  check (*parts == *again);
  const auto copied = checked (append_fragment ({}, again));
  check (copied->stack.front ().name_edited
         && !copied->stack.back ().name_edited);
}

void
_recipes (const cases::profile &paths, catalog_store &store)
{
  edit image{};
  image.stack = { { first, exposure_settings{ 1 }, false } };
  const auto source = checked (rename_instance (image, first, "1"));
  const auto preset = capture_preset (source, first, { "ev" }, true);
  save_preset (store, "warm", preset, {}, { .automatic = true });
  const auto file = paths.output / "warm.dtpreset";
  export_recipe (file, store, { "exposure", "warm" });
  catalog_store destination (paths.output / "imported");
  import_recipe (file, destination);
  const auto choice = automatic_preset (destination, "exposure", {}).value ();
  check (choice.name == "warm" && choice.settings.edited_name == "1");
  const auto automatic
      = checked (name_preset (cases::valid (image), first, "1", true));
  check (!automatic->stack.front ().enabled);
  check (
      capture_preset (automatic, first, { "ev" }, false).edited_name.empty ());
  const auto applied
      = checked (apply_preset (*automatic, first, choice.settings));
  const auto named = checked (name_preset (applied, first, choice.name, true,
                                           choice.settings.edited_name));
  check (*named == *source && *applied != *named);
  check (checked (name_preset (named, first, "sky", true, "saved")) == named);
  check (checked (name_preset (applied, first, choice.name, false, "1"))
         == applied);
  check (!name_preset (named, second, "sky", true));
  const std::string limit (4096, 'x');
  const auto longer = limit + 'y';
  const auto trimmed
      = checked (name_preset (applied, first, " " + limit + " ", true));
  check (trimmed->stack.front ().name == limit);
  const auto unnamed = checked (name_preset (applied, first, longer, true));
  auto expected = *applied;
  expected.stack.front ().name.clear ();
  check (*unnamed == expected);
  check (*checked (name_preset (applied, first, longer, true, "1"))
         == *source);
  check (!rename_instance (*applied, first, longer));
  check (!name_preset (applied, first, "label", true, longer));
  auto labeled = preset;
  labeled.edited_name = limit;
  check (decode_settings (encode_settings (labeled)).edited_name == limit);
  labeled.edited_name = longer;
  check (cases::rejected ([&] { encode_settings (labeled); }));
  labeled.edited_name = std::string (1, '\0');
  check (cases::rejected ([&] { encode_settings (labeled); }));
  image.stack.front ().name_edited = true;
  check (!validate_order (image));
}

void
_styles ()
{
  edit image{};
  image.stack = { { first, ops::scalepixels_settings{} } };
  const auto manual = checked (rename_instance (image, first, "custom"));
  const auto automatic
      = checked (name_preset (cases::valid (image), first, "preset", true));
  check (*checked (append_fragment (*manual, checked (detach (automatic))))
         == *manual);
  check (*checked (append_fragment (*automatic, checked (detach (manual))))
         == *automatic);

  image.stack = { { first, exposure_settings{}, true, mask_id{ 1 } } };
  image.stack.front ().mask_locked = true;
  image.masks = { { mask_id{ 1 }, { first, .5f } } };
  const auto locked = checked (rename_instance (image, first, "protected"));
  const auto restored
      = checked (overwrite_operations ({}, locked, checked (detach (manual))));
  const auto &kept = cases::step<exposure_settings> (*restored);
  check (kept.name == "protected" && kept.name_edited);
}
}

int
main ()
{
  cases::profile paths;
  catalog_store store (paths.database);
  _history (paths, store);
  _recipes (paths, store);
  _styles ();
}
