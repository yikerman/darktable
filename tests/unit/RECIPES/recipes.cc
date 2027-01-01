/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/activity.h"
#include "catalog/catalog_schema/schema.h"
#include "catalog/edit_presets.h"
#include "catalog/library.h"
#include "catalog/portable.h"
#include "catalog/style_file.h"
#include "ops/demosaic/settings.h"
#include "ops/exposure/settings.h"
#include "ops/overlay/settings.h"
#include "ops/rawprepare/settings.h"
#include "ops/scalepixels/settings.h"
#include "session/edit_action.h"
#include "session/session_store.h"
#include "tests/unit/RECORDS/state.h"
#include "tests/unit/UPGRADE/stored.h"
#include "tests/unit/support/edits.h"

#include <algorithm>
#include <fstream>

using namespace dt;
using cases::check;

namespace
{
constexpr instance_id first{ 3 }, second{ 6 };

void
_upgrade (const cases::profile &paths)
{
  const auto file = paths.output / "v7";
  cases::restore_dump (file, "catalog-5.sql");
  cases::run_raw (file, std::string (catalog_steps ()[0]) + catalog_steps ()[1]
                            + "PRAGMA user_version=7");
  const auto bytes = cases::read_bytes (file);
  const auto inspect = [] (catalog_store &store)
    {
      check (statement (
                 store,
                 "SELECT 1 FROM pragma_user_version() WHERE user_version=?",
                 first_catalog + std::ssize (catalog_steps ()))
                 .step ());
      check (read_activity (store, { 1 }).edited
             && version_location (store, { 1 }) == "/photograph");
      check (
          count_values (store, {}, collection_property::history).at ("altered")
          == 1);
      statement rows (store, "SELECT id,hex(edit) FROM revisions ORDER BY id");
      std::map<std::int64_t, std::string> revisions;
      while (rows.step ())
        revisions.emplace (rows.integer (0), rows.text (1));
      check (revisions.size () == 2
             && !statement (store, "PRAGMA foreign_key_check").step ());
      return revisions;
    };
  const auto edits = [&]
    {
      auto readonly = catalog_store::read_only (file);
      return inspect (readonly);
    }();
  check (cases::read_bytes (file) == bytes);
  catalog_store upgraded (file);
  check (inspect (upgraded) == edits);
  const auto backup = cases::open_raw (file.string () + ".v7");
  check (sqlite3_exec (backup.get (), "SELECT id,edited FROM versions",
                       nullptr, nullptr, nullptr)
         == SQLITE_OK);
}

void
_old_initial (const cases::profile &paths, edit_events &events)
{
  catalog_store store (paths.output / "old-initial");
  const auto file = paths.output / "old-initial-photo";
  std::ofstream (file) << "initial";
  edit root{};
  root.source = pinned_source::read (file)->id ();
  const photo_import photo{ file, cases::valid (root), {} };
  const auto id = import_photos (store, events, std::array{ photo }).front ();
  {
    catalog_write tx (store);
    statement (tx, "INSERT INTO revisions(source,edit) VALUES(?,x'01')",
               root.source.bytes)
        .run ();
    statement (tx,
               "UPDATE versions SET initial=last_insert_rowid() WHERE id=?",
               id.value)
        .run ();
    tx.commit ();
  }
  auto doc = document_session::open (store, id);
  root.stack.push_back ({ first, exposure_settings{ 1 } });
  doc.editor.apply (cases::valid (root));
  check (doc.save (store, events));
  check (read_activity (store, id).edited);
  check (*read_document (store, id).root == root);
  check (reset_edits (
             store, events,
             std::array{ reset_target{ doc.version (), photo.defaults } })
             .has_value ());
  check (!read_activity (store, id).edited);
}

void
_stage_reference (const cases::profile &paths, edit_events &events, bool layer)
{
  catalog_store store (paths.output / (layer ? "layer" : "producer"));
  const auto file = paths.output / "mask-photo";
  std::ofstream (file) << "mask";
  constexpr instance_id consumer{ 7 };
  constexpr mask_id threshold_id{ 4 };
  edit root{};
  root.source = pinned_source::read (file)->id ();
  root.stack = { { first, exposure_settings{}, false },
                 { second, exposure_settings{ 2 } },
                 { consumer, exposure_settings{ -1 }, true, threshold_id } };
  if (layer)
    root.stack.back () = { consumer, overlay_settings{ { {}, first } } };
  else
    root.masks.emplace (
        threshold_id,
        mask{ first, threshold{ guide::input, channel::red, .5f } });
  const photo_import photo{ file, cases::valid (root), {} };
  const auto id = import_photos (store, events, std::array{ photo }).front ();
  auto doc = document_session::open (store, id);
  check (!read_activity (store, id).edited);
  // the mask or layer now reads the exposed pixels
  doc.editor.apply (checked (move_instance (root, first, consumer)));
  check (doc.save (store, events) && read_activity (store, id).edited);
  doc.editor.apply (photo.defaults);
  check (doc.save (store, events) && !read_activity (store, id).edited);
}

void
_history (const cases::profile &paths, edit_events &events)
{
  const auto db = paths.output / "history";
  catalog_store store (db);
  const auto path = paths.output / "source";
  std::ofstream (path) << "image";
  edit root{};
  root.source = pinned_source::read (path)->id ();
  const photo_import photo{ path,
                            cases::valid (root),
                            { { "kind", "standard" } } };
  const auto id = import_photos (store, events, std::array{ photo }).front ();
  auto check_state = [&] (const std::string &kind)
    {
      auto reader = catalog_store::read_only (db);
      check (read_activity (reader, id).edited == (kind == "altered"));
      const auto counts
          = count_values (reader, {}, collection_property::history);
      check (counts.size () == 1 && counts.at (kind) == 1);
      browse_query query;
      query.rules.push_back ({ collection_test{ collection_property::history,
                                                comparison::equal, kind } });
      check (collect (reader, query, decode_edit).size () == 1);
      const auto old = *find_version (store, id);
      const auto change = compress_history (store, events, std::array{ old });
      check (change && change->updates.size () == 1
             && find_version (reader, id)->head != old.head);
      check (*load_owned_revision (reader, change->updates.front ().after).root
             == *load_owned_revision (reader, *old.head).root);
      check (collect (reader, query, decode_edit).size () == 1);
      check (undo_style (store, events, *change)
             && find_version (reader, id)->head == old.head);
    };
  check_state ("basic");
  const auto before = *find_version (store, id);
  save_preset (store, "auto", { exposure_settings{ 2 }, { "ev" } }, {},
               { .automatic = true });
  check (import_photos (store, events, std::array{ photo }).front () == id
         && find_version (store, id)->head == before.head);
  check_state ("basic");
  const auto reset = reset_edits (
      store, events, std::array{ reset_target{ before, photo.defaults } });
  check (reset && reset->updates.size () == 1);
  check_state ("auto applied");
  check (undo_style (store, events, *reset));
  check_state ("basic");
  check (redo_style (store, events, *reset));
  check_state ("auto applied");
  auto doc = document_session::open (store, id);
  const auto initial = doc.version ().head;
  edit_actions actions (doc.editor, events);
  check (
      actions.send (doc.editor.id (),
                    replace_settings{ doc.editor.current ()->stack.front ().id,
                                      exposure_settings{ 1 } })
          == action_result::changed
      && doc.save (store, events));
  check_state ("altered");
  check (actions.send (doc.editor.id (), undo{}) == action_result::changed
         && doc.save (store, events));
  check (doc.version ().head != initial);
  check_state ("auto applied");
  check (actions.send (doc.editor.id (),
                       add_default{ { { 17 }, defaults ("velvia"), false } })
             == action_result::changed
         && doc.save (store, events));
  check_state ("auto applied");
  check (actions.send (doc.editor.id (), undo{}) == action_result::changed
         && doc.save (store, events));
  check (remove_style (store, "auto", "exposure"));
  check_state ("auto applied");
  const auto reverted = reset_edits (
      store, events,
      std::array{ reset_target{ doc.version (), photo.defaults } });
  check (reverted.has_value ());
  check_state ("basic");
  check (undo_style (store, events, *reverted));
  check_state ("auto applied");
  const auto copy = duplicate_version (store, events, id);
  check (count_values (store, {}, collection_property::history)
             .at ("auto applied")
         == 2);
  check (!read_activity (store, copy).edited);
}

void
_instances (catalog_store &store, edit_events &events,
            const cases::profile &paths)
{
  const auto file = paths.output / "original";
  std::ofstream (file) << "snapshot";
  const auto source = import_source (store, events, file);
  const auto destination = duplicate_version (store, events, source);
  edit original{};
  original.source = find_version (store, source)->source;
  original.stack
      = { { first, exposure_settings{ 3 }, true, mask_id{ 4 }, .75f },
          { second, exposure_settings{ 2 }, false, mask_id{ 5 } },
          { { 8 }, ops::scalepixels_settings{ 1.5f } },
          { { 10 }, defaults ("flip") } };
  const auto raster = cases::sample_lut ();
  original.masks
      = { { { 4 }, { first, raster.id () } },
          { { 5 },
            { second, mask_group{ { { 4 }, DT_MASKS_COMBINE_PRODUCT } } } } };
  revision_resources resources;
  resources.originals.try_emplace (original.source);
  resources.assets.emplace (raster.id (), raster);
  auto initial = *find_version (store, source);
  const auto saved = save_revision (store, events, initial,
                                    cases::valid (original), resources);
  check (saved.has_value ());
  const auto owned = load_owned_revision (store, *saved);
  const auto snapshot = copy_parts (owned.root, owned.resources);
  check (snapshot.fragment->stack.size () == 2
         && snapshot.fragment->masks.size () == 2);
  const auto scale
      = copy_parts (owned.root, owned.resources, std::set{ instance_id{ 8 } });
  check (scale.fragment->stack.size () == 1 && scale.fragment->masks.empty ()
         && scale.resources.assets.empty ());
  check (cases::rejected ([&] { choose_parts (snapshot, { second }); }));
  check (cases::rejected (
      [&] { capture_preset (owned.root, second, { "ev" }, true); }));
  auto renamed = original;
  renamed.stack[2].enabled = false;
  renamed.stack[2].name = "custom";
  renamed.stack[2].name_edited = true;
  auto merged = checked (append_fragment (renamed, scale.fragment));
  check (merged->stack.size () == 4 && merged->stack[2].enabled
         && merged->stack[2].id == instance_id{ 8 });
  check (merged->stack[2].name == "custom" && merged->stack[2].name_edited);
  auto changed = original;
  changed.stack.front ().params = exposure_settings{ -1 };
  check (save_revision (store, events, *find_version (store, source),
                        cases::valid (changed), resources)
             .has_value ());
  const auto snapshot_file = paths.output / "snapshot_file.dtsnapshot";
  export_portable (snapshot_file, store,
                   version_info{ source, initial.source, *saved },
                   portable_originals::reference);
  {
    catalog_store receiver (paths.output / "snapshots");
    const auto transfer = import_portable (receiver, events, snapshot_file);
    check (*load_owned_revision (receiver, transfer.head).root == original);
  }
  check (remove_version (store, events, source));
  const auto target = *find_version (store, destination);
  auto result = apply_style (store, events, std::array{ target }, snapshot);
  check (result && result->updates.size () == 1);
  const auto copy
      = load_owned_revision (store, result->updates.front ().after);
  check (copy.root->stack.front ().params.get ("ev") == 3
         && copy.resources.assets.contains (raster.id ()));
  const auto again = checked (
      preview_style (copy.root, snapshot.fragment, paste_mode::append));
  check (again->stack.size () == 4 && again->masks.size () == 4);
  const auto replaced = checked (
      preview_style (again, snapshot.fragment, paste_mode::overwrite));
  check (replaced->stack.size () == 2 && replaced->masks.size () == 2);
  const auto a = replaced->stack[0].coverage.value (),
             b = replaced->stack[1].coverage.value ();
  check (
      std::get<mask_group> (replaced->masks.at (b).value).members.at (0).child
      == a);
  const auto other = duplicate_version (store, events, destination);
  const auto before = cases::library_state (store);
  check (!apply_style (store, events,
                       std::array{ *find_version (store, other), target },
                       snapshot));
  check (cases::library_state (store) == before);

  const auto duplicated = duplicate_with_style (
      store, events, std::array{ *find_version (store, destination) },
      snapshot, paste_mode::append);
  check (duplicated.places.size () == 1);
  const auto duplicate = duplicated.places.begin ()->first;
  check (read_document (store, duplicate).root->stack.size () == 4);
  check (undo_facts (store, events, duplicated)
         && !find_version (store, duplicate));
  check (undo_facts (store, events, inverse (duplicated))
         && read_document (store, duplicate).root->stack.size () == 4);

  const auto current = *find_version (store, destination);
  const auto pair = std::array{ snapshot, snapshot };
  const auto layered = apply_styles (store, events, std::array{ current },
                                     pair, paste_mode::overwrite);
  check (layered && layered->updates.size () == 1);
  const auto combined = read_document (store, destination);
  check (combined.root->stack.size () == 4 && combined.root->masks.size () == 4
         && combined.resources.assets.contains (raster.id ()));
  check (!apply_styles (store, events, std::array{ current }, pair,
                        paste_mode::append));
  check (undo_style (store, events, *layered)
         && find_version (store, destination)->head == current.head);
  const auto copies = duplicate_with_styles (
      store, events, std::array{ current }, pair, paste_mode::overwrite);
  check (copies.places.size () == 2);
  for (const auto &[id, place] : copies.places)
    check (read_document (store, id).root->stack.size () == 2);
  check (undo_facts (store, events, copies));
  for (const auto &[id, place] : copies.places)
    check (!find_version (store, id));

  save_style (store, "portrait", snapshot.fragment, snapshot.resources,
              { .description = "shared masks" });
  check (style_names (store, "MASKS")
         == std::vector<std::string>{ "portrait" });
  const auto package = paths.output / "portrait.dtstyle2";
  export_recipe (package, store, { {}, "portrait" });
  catalog_store empty (paths.output / "receiver");
  check (import_recipe (package, empty).name == "portrait");
  const auto imported = load_style (empty, "portrait");
  check (*imported.fragment == *snapshot.fragment
         && imported.resources.assets == snapshot.resources.assets);
  check (recipe_settings (empty, {}, "portrait").description
         == "shared masks");
  check (inspect_recipe (package).name == "portrait");
  save_style (empty, "portrait", scale.fragment, {}, {}, "portrait");
  check (cases::rejected (
      [&] { import_recipe (package, empty, "", "another"); }));
  check (*load_style (empty, "portrait").fragment == *scale.fragment);
  import_recipe (package, empty, "", "portrait");
  {
    auto reader = catalog_store::read_only (empty.file ());
    check (*load_style (reader, "portrait").fragment == *snapshot.fragment);
  }
  cases::run_raw (package,
                  "UPDATE styles SET edit=CAST(replace(CAST(edit AS "
                  "TEXT),'exposure','obsolete') AS BLOB),name='broken'");
  try
    {
      import_recipe (package, empty);
      check (false);
    }
  catch (const std::invalid_argument &error)
    {
      check (std::string_view (error.what ()).contains ("obsolete"));
    }
  check (style_names (empty) == std::vector<std::string>{ "portrait" });

  const auto nested = paths.output / "nested.dtstyle2";
  const auto ref = *find_version (store, destination)->head;
  auto body = *snapshot.fragment;
  body.stack.push_back ({ { 54 }, overlay_settings{ { ref, {} } } });
  auto closure = copy.resources;
  closure.revisions.emplace (ref, copy.root);
  save_style (store, "nested", checked (validate_fragment (body)), closure);
  export_recipe (nested, store, { {}, "nested" });
  check (import_recipe (nested, empty).name == "nested");
  const auto linked = load_style (empty, "nested");
  const auto rewritten
      = layer_of (linked.fragment->stack.back ().params)->revision.value ();
  check (rewritten != ref
         && *linked.resources.revisions.at (rewritten) == *copy.root);
  check (linked.resources.assets.contains (raster.id ()));

  auto partial = capture_preset (owned.root, first, { "ev" }, true);
  check (cases::rejected ([&] { save_preset (store, "missing", partial); }));
  save_preset (store, "mask", partial, resources);
  revision_resources pinned;
  partial = load_preset (store, "exposure", "mask", &pinned);
  check (pinned.assets.contains (raster.id ()));
  const auto file_preset = paths.output / "mask.dtpreset2";
  export_recipe (file_preset, store, { "exposure", "mask" });
  check (
      cases::rejected ([&] { import_recipe (file_preset, empty, "velvia"); }));
  check (import_recipe (file_preset, empty, "exposure").name == "mask");
  revision_resources restored;
  const auto incoming = load_preset (empty, "exposure", "mask", &restored);
  check (incoming.blend == partial.blend && restored.assets == pinned.assets);
  const auto masked = checked (apply_preset (original, second, partial));
  check (masked->stack[1].enabled && masked->stack[1].opacity == .75f
         && masked->masks.size () == 3);
  check (masked->masks.at (*masked->stack[1].coverage).producer == second);
  original.stack[1].mask_locked = true;
  const auto locked = checked (apply_preset (original, second, partial));
  check (locked->stack[1].enabled && locked->stack[1].coverage == mask_id{ 5 }
         && locked->masks == original.masks);
}

void
_rules (catalog_store &store)
{
  recipe_options rule{ .automatic = true,
                       .matching_only = true,
                       .conditions = { { "make", "Ni*" },
                                       { "iso", {}, 100, 400 },
                                       { "iso", {}, 800, 800 } } };
  const metadata_fields facts{ { "make", "Nikon" }, { "iso", "400" } };
  save_preset (store, "old", { exposure_settings{ 1 }, { "ev" } }, {}, rule);
  save_preset (store, "new", { exposure_settings{ 2 }, { "ev" } }, {}, rule);
  check (recipe_settings (store, "exposure", "new") == rule);
  check (
      automatic_preset (store, "exposure", facts)->settings.values.get ("ev")
      == 2);
  check (!automatic_preset (store, "exposure",
                            { { "make", "Nikon" }, { "iso", "401" } }));
  check (matching_presets (store, "exposure", {})
         == std::vector<std::string>{ "mask" });
  ++rule.rank;
  save_preset (store, "winner", { exposure_settings{ 3 }, { "ev" } }, {},
               rule);
  save_preset (store, "later", { exposure_settings{ 4 }, { "ev" } }, {},
               { .automatic = true, .conditions = rule.conditions });
  auto initial = apply_defaults (store, cases::valid (), facts);
  check (initial.automatic && initial.root->stack.size () == 1
         && initial.root->stack.front ().params.get ("ev") == 3);
  rule.conditions.front ().pattern = "Panasonic";
  save_preset (store, "updated", { exposure_settings{ -1 }, { "ev" } }, {},
               rule, "winner");
  check (initial.root->stack.front ().params.get ("ev") == 3
         && apply_defaults (store, cases::valid (), facts)
                    .root->stack.front ()
                    .params.get ("ev")
                == 4);
  check (!apply_defaults (store, cases::valid (), {}).automatic);
}

void
_workflows (const cases::profile &paths)
{
  catalog_store store (paths.output / "workflows");
  edit sensor{};
  sensor.input.kind = input_kind::bayer;
  sensor.stack = { { { 1 }, rawprepare_settings{} },
                   { { 2 }, demosaic_settings{} },
                   { { 3 }, exposure_settings{ .ev = .7f } } };
  const auto basic = cases::valid (sensor);
  const metadata_fields facts{ { "kind", "raw" },
                               { "make", "NIKON CORPORATION" },
                               { "model", "NIKON D5100" },
                               { "iso", "200" } };
  check (workflow (store) == pixel_workflow::sigmoid);
  check (operation ("sigmoid").workflow == pixel_workflow::sigmoid
         && operation ("filmicrgb").workflow == pixel_workflow::filmic
         && operation ("agx").workflow == pixel_workflow::agx
         && operation ("basecurve").workflow == pixel_workflow::display);
  if (const auto *film = find_operation ("spektrafilm"))
    check (film->workflow == pixel_workflow::spektrafilm);
  for (const auto *spec : operations ())
    if (spec->workflow)
      {
        set_workflow (store, *spec->workflow);
        const auto selected = apply_defaults (store, basic, facts);
        check (selected.automatic);
        check (
            std::ranges::count_if (
                selected.root->stack,
                [] (const instance &item)
                  {
                    return operation (item.params.name).workflow.has_value ();
                  })
            == 1);
        check (selected.root->stack.back ().params.name == spec->name);
        check (selected.root->stack.back ().name
               == (*spec->workflow == pixel_workflow::display
                       ? "display-referred default"
                       : "scene-referred default"));
        if (*spec->workflow == pixel_workflow::display)
          {
            const auto generic = selected.root->stack.back ().params;
            set_workflow (store, *spec->workflow, true);
            const auto camera = apply_defaults (store, basic, facts);
            check (generic != camera.root->stack.back ().params
                   && camera.root->stack.back ().name
                          == "display-referred default");
            check (preferred_settings (store, *spec, facts, true)
                   == preset (spec->name, spec->presets.front ()));
          }
        check (!apply_defaults (store, cases::valid (), {}).automatic);
      }
  set_workflow (store, pixel_workflow::none);
  const auto none = apply_defaults (store, basic, facts);
  check (!none.automatic && none.root->stack.size () == 2);
  // highlights participates in an RGB replacement but stays in the
  // destination's sensor setup on a mosaic
  const auto tone = checked (validate_fragment (
      { { { { 51 }, exposure_settings{ .ev = 2 } } }, {} }));
  for (const auto &root : { basic, cases::valid () })
    {
      const auto with = checked (
          insert_default (*root, { { 17 }, defaults ("highlights") }));
      const auto replaced
          = checked (preview_style (with, tone, paste_mode::overwrite));
      check (bool (find_instance (*replaced, { 17 }))
             == (root->input.kind != input_kind::rgb));
    }
  const operation_preset camera{
    "camera",
    {},
    {},
    { .camera = preset_camera{ "NIKON CORPORATION", "NIKON D5100", 200, 300 } }
  };
  check (eligible (camera, facts, {}, {}));
  auto alternate = facts;
  alternate["exif_make"] = alternate.at ("make");
  alternate["exif_model"] = alternate.at ("model");
  alternate["make"] = "Nikon";
  alternate["model"] = "D5100";
  check (eligible (camera, alternate, {}, {}));
  auto incomplete = alternate;
  incomplete.erase ("exif_model");
  incomplete["model"] = facts.at ("model");
  check (!eligible (camera, incomplete, {}, {}));
  alternate["iso"] = "301";
  check (!eligible (camera, alternate, {}, {}));
  alternate["iso"] = "300";
  alternate["kind"] = "standard";
  check (!eligible (camera, alternate, {}, {}));
  if (const auto *spec = find_operation ("tonecurve"))
    {
      int filtered = 0;
      for (const auto &entry : spec->presets)
        if (entry.options.camera)
          {
            auto matching = facts;
            matching["make"] = entry.options.camera->maker;
            matching["model"] = entry.options.camera->model;
            check (eligible (entry, matching, {}, {}));
            matching["kind"] = "standard";
            check (!eligible (entry, matching, {}, {}));
            ++filtered;
          }
      check (filtered == 7);
    }
}

void
_presets (catalog_store &store, edit_events &events,
          const cases::profile &paths)
{
  for (const auto *spec : operations ())
    {
      const std::string_view name = spec->name;
      check (spec->unsafe_copy
             == (name == "rawprepare" || name == "flip"
                 || name == "scalepixels" || name == "lens"));
      for (const auto &entry : spec->presets)
        {
          const auto preset = builtin_preset (*spec, entry);
          const auto restored = decode_settings (encode_settings (preset));
          check (restored.values == preset.values
                 && restored.keys == preset.keys
                 && restored.blend == preset.blend
                 && restored.enabled == preset.enabled);
        }
    }
  for (const auto *name : { "exposure", "dither" })
    {
      const auto &spec = operation (name);
      const auto path = paths.output / name;
      std::ofstream (path) << name;
      const auto id = import_source (store, events, path);
      auto session = document_session::open (store, id);
      auto &editor = session.editor;
      edit_actions actions (editor, events);
      auto values = defaults (name);
      const bool exposure = std::string_view (name) == "exposure";
      if (exposure)
        values.fields.at ("black") = -.25f;
      else
        values.fields.at ("damping") = -20.f;
      check (
          actions.send (editor.id (), add_default{ { first, values, false } })
          == action_result::changed);
      const auto before = editor.current ();
      const auto preset
          = exposure ? partial_settings{ exposure_settings{ 1 }, { "ev" } }
                     : builtin_preset (spec, spec.presets.front ());
      const auto next = checked (apply_preset (*before, first, preset));
      check (actions.send (editor.id (), apply_revision{ before, next })
             == action_result::changed);
      check (editor.current ()->stack.front ().enabled);
      if (exposure)
        check (editor.current ()->stack.front ().params.get ("black") == -.25f
               && editor.current ()->stack.front ().params.get ("ev") == 1);
      else
        check (editor.current ()->stack.front ().params.get ("damping")
               == -200);
      check (actions.send (editor.id (), undo{}) == action_result::changed
             && editor.current () == before);
      check (session.save (store, events));
      check (!read_document (store, id).root->stack.front ().enabled);
      check (actions.send (editor.id (), redo{}) == action_result::changed
             && session.save (store, events));
      check (*read_document (store, id).root == *next);
    }
}
}

int
main ()
{
  cases::profile paths;
  catalog_store store (paths.database);
  edit_events events;
  _workflows (paths);
  _upgrade (paths);
  _old_initial (paths, events);
  _stage_reference (paths, events, false);
  _stage_reference (paths, events, true);
  _history (paths, events);
  _instances (store, events, paths);
  _rules (store);
  _presets (store, events, paths);
}
