/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/activity.h"
#include "catalog/edit_presets.h"
#include "catalog/portable.h"
#include "ops/demosaic/settings.h"
#include "ops/rawprepare/settings.h"
#include "session/edit_action.h"
#include "session/prepare_import.h"
#include "session/session_store.h"
#include "tests/unit/OP_crop/labels.h"
#include "tests/unit/OP_demosaic/fixtures.h"
#include "tests/unit/support/profile.h"

#include <print>

using namespace dt;
using cases::check;
using enum reconstruction;

namespace
{
constexpr instance_id target{ 7 };

valid_edit
_sensor (input_kind kind, demosaic_settings settings, instance_id id)
{
  edit image{};
  image.input.kind = kind;
  image.stack = { { { 1 }, rawprepare_settings{} }, { id, settings } };
  return cases::valid (image);
}

void
_methods ()
{
  using enum input_kind;
  const auto check_pair = [] (input_kind from, reconstruction method,
                              input_kind to, reconstruction expected)
    {
      const auto source = _sensor (from, { method }, { 2 });
      const auto destination = _sensor (to, default_demosaic (to), target);
      const auto choice = decode_settings (encode_settings (
          capture_preset (source, { 2 }, { "method" }, false)));
      const auto result
          = checked (apply_preset (*destination, target, choice));
      auto desired = *destination;
      desired.stack.back ().params = demosaic_settings{ expected };
      check (*result == desired);
      const auto copied
          = decode_fragment (encode_fragment (checked (detach (source))));
      check (*checked (append_fragment (*destination, copied)) == desired);
      check (*checked (replace_operations (*destination, copied)) == desired);
    };

  for (auto method : { ppg, amaze, vng4, rcd, lmmse, rcd_dual, amaze_dual,
                       reconstruction::monochrome, photosites })
    {
      check_pair (bayer, method, bayer, method);
      check_pair (bayer, method, xtrans,
                  method == rcd_dual || method == amaze_dual ? markesteijn_dual
                                                             : markesteijn);
    }
  for (auto method : { vng, markesteijn, markesteijn3, fdc, markesteijn_dual,
                       reconstruction::monochrome, photosites })
    {
      check_pair (xtrans, method, xtrans, method);
      check_pair (xtrans, method, bayer,
                  method == markesteijn_dual ? rcd_dual : rcd);
    }
  check_pair (xtrans, photosites, four_color, vng4);
  check_pair (bayer, photosites, four_color, photosites);
  check_pair (bayer, amaze_dual, four_color, vng4);
  check_pair (input_kind::monochrome, reconstruction::monochrome, four_color,
              vng4);
  check_pair (four_color, vng4, xtrans, markesteijn);
  check_pair (xtrans, markesteijn_dual, input_kind::monochrome,
              reconstruction::monochrome);
}

void
_choices ()
{
  const auto canon = _sensor (input_kind::bayer, { monochrome }, target);
  const auto fuji = _sensor (input_kind::xtrans, { monochrome }, { 3 });
  const auto previous = checked (detach (canon));
  const auto later = checked (detach (fuji));
  const auto changed = checked (update_fragment (
      previous, {}, later, { .include = { { 3 } }, .order = true }));
  const auto restored = decode_fragment (encode_fragment (changed));
  check (restored->stack == previous->stack);
  const auto color = _sensor (input_kind::bayer, { rcd }, target);
  check (*checked (append_fragment (*canon, restored)) == *color);
  check (*checked (append_fragment (*canon, previous)) == *canon);
  auto labeled = *canon;
  labeled.stack.back ().name = "on camera";
  labeled.stack.back ().name_edited = true;
  const auto replaced = checked (replace_operations (labeled, restored));
  labeled.stack.back ().params = demosaic_settings{ rcd };
  check (*replaced == labeled);
  check (!checked (update_fragment (previous, {}, later, {}))
              .choices ()
              .source_mosaic);
  check (!checked (
              update_fragment (previous, {}, later, { { { 3 } }, { { 3 } } }))
              .choices ()
              .source_mosaic);

  // partial presets leave an unselected destination method alone
  const auto partial = _sensor (
      input_kind::xtrans,
      { .method = markesteijn_dual, .dual_threshold = .61f }, { 3 });
  const auto threshold
      = capture_preset (partial, { 3 }, { "dual_threshold" }, false);
  const auto touched = checked (apply_preset (*canon, target, threshold));
  const demosaic_settings unchanged{ .method = monochrome,
                                     .dual_threshold = .61f };
  check (touched->stack.back ().params == operation_values (unchanged));
  const partial_settings legacy{ demosaic_settings{ monochrome },
                                 { "method" } };
  check (*checked (apply_preset (*color, target,
                                 decode_settings (encode_settings (legacy))))
         == *canon);
  check (*checked (append_fragment ({}, restored)) == edit{});
  edit linear{};
  linear.input.kind = input_kind::linear_raw;
  linear.stack.push_back ({ { 1 }, rawprepare_settings{} });
  check (*checked (append_fragment (linear, restored)) == linear);

  const auto bayer = _sensor (input_kind::bayer,
                              { .method = amaze_dual,
                                .greens = green_match::both,
                                .smooth = 3,
                                .sharpen = true,
                                .radius = .77f },
                              { 2 });
  const auto four = _sensor (input_kind::four_color, { vng4 }, target);
  const auto applied
      = checked (append_fragment (*four, checked (detach (bayer))));
  const demosaic_settings expected{ .method = vng4, .radius = .77f };
  check (applied->stack.back ().params == operation_values (expected));
  auto wrong = checked (detach (bayer)).choices ();
  wrong.source_mosaic = input_kind::xtrans;
  check (!validate_fragment (*checked (detach (bayer)), wrong));
  wrong.source_mosaic = input_kind{ 99 };
  check (!validate_fragment (*previous, wrong));
  check (!validate_fragment ({ { bayer->stack.front () }, {} }));
}

void
_history (const cases::profile &paths, const photo_import &source,
          const photo_import &destination, reconstruction method,
          reconstruction expected)
{
  auto directory = paths.output / source.location.filename ().stem ();
  std::filesystem::create_directory (directory);
  catalog_store store (directory / "manual.db");
  edit_events events;
  const auto version
      = import_photos (store, events, std::array{ destination }).front ();
  edit authored = *source.defaults;
  auto &row = cases::step<demosaic_settings> (authored);
  const demosaic_settings settings{ .method = method,
                                    .greens = source.defaults->input.kind
                                                      == input_kind::bayer
                                                  ? green_match::both
                                                  : green_match::none,
                                    .dual_threshold = .61f,
                                    .smooth = 3,
                                    .sharpen = true,
                                    .radius = .77f };
  row.params = settings;
  const auto original = cases::valid (authored);
  auto converted = settings;
  converted.greens = green_match::none;
  converted.method = expected;
  auto doc = document_session::open (store, version);
  auto &editor = doc.editor;
  edit_actions actions (editor, events);
  const auto before = editor.current ();
  const auto id = cases::step<demosaic_settings> (*before).id;
  edit desired = *before;
  cases::step<demosaic_settings> (desired).params = converted;
  const auto count = editor.revisions ().size ();
  check (actions.send (editor.id (), replace_settings{ id, settings })
         == action_result::rejected);
  check (editor.revisions ().size () == count && editor.current () == before);
  std::vector<std::string> keys;
  for (const auto &[key, value] : row.params.fields)
    keys.push_back (key);
  const auto captured = capture_preset (original, row.id, keys, false);
  save_preset (store, "dual", captured);
  const auto preset = load_preset (store, demosaic_settings::name, "dual");
  const auto revised = checked (apply_preset (*before, id, preset));
  check (*revised == desired);
  check (actions.send (editor.id (), apply_revision{ before, revised })
         == action_result::changed);
  check (editor.revisions ().size () == count + 1);
  check (actions.send (editor.id (), undo{}) == action_result::changed
         && editor.current () == before && doc.save (store, events));
  check (!read_activity (store, version).edited);
  check (actions.send (editor.id (), redo{}) == action_result::changed
         && doc.save (store, events));
  check (*document_session::open (store, version).editor.current ()
         == desired);
  check (read_activity (store, version).edited);

  const auto selected = copy_parts (original, {}, std::set{ row.id });
  check (selected.fragment->stack.size () == 1);
  save_style (store, "method", selected.fragment);
  const auto style = load_style (store, "method");
  for (auto mode : { paste_mode::append, paste_mode::overwrite })
    {
      const auto preview
          = checked (preview_style (before, style.fragment, mode));
      check (find_instance (*preview, id)->params
             == operation_values (converted));
      check (cases::step<rawprepare_settings> (*preview)
             == cases::step<rawprepare_settings> (*before));
    }
  const auto reset = select_style (style, { { row.id }, { row.id } });
  const auto resolved = checked (
      resolve_style (store, version, revised, reset, paste_mode::append));
  check (
      *checked (preview_style (revised, resolved.fragment, paste_mode::append))
      == *before);
  // a portable snapshot has no imported initial revision
  const auto path = directory / "photo.dtsnapshot";
  export_portable (path, store, version, portable_originals::reference);
  catalog_store receiver (directory / "receiver.db");
  const auto imported_version
      = import_portable (receiver, events, path).version;
  const auto offline = read_document (receiver, imported_version);
  check (!offline.initial);
  const auto reset_copy = checked (resolve_style (
      receiver, imported_version, offline.root, reset, paste_mode::append));
  const auto native = checked (
      preview_style (offline.root, reset_copy.fragment, paste_mode::append));
  const auto wanted = destination.defaults->input.kind == input_kind::bayer
                          ? rcd
                          : markesteijn;
  check (find_instance (*native, id)->params.as<demosaic_settings> ().method
         == wanted);
  save_preset (store, "auto", captured, {}, { .automatic = true });
  const auto matching = checked (
      resolve_style (store, version, before, reset, paste_mode::append));
  check (
      *checked (preview_style (before, matching.fragment, paste_mode::append))
      == desired);
  const auto defaults = copy_parts (source.defaults, {});
  const auto from_defaults
      = checked (append_fragment (*revised, defaults.fragment));
  check (find_instance (*from_defaults, id)
             ->params.as<demosaic_settings> ()
             .method
         == wanted);
  const auto ordinary = copy_parts (original, {});
  check (cases::step<demosaic_settings> (
             *checked (append_fragment (*before, ordinary.fragment)))
             .params
         == operation_values (converted));

  catalog_store automatic (directory / "auto.db");
  save_preset (automatic, "dual", captured, {}, { .automatic = true });
  check (*apply_defaults (automatic, cases::valid (), {}).root == edit{});
  const auto imported
      = import_photos (automatic, events, std::array{ destination }).front ();
  cases::step<demosaic_settings> (desired).name = "dual";
  check (*document_session::open (automatic, imported).editor.current ()
         == desired);
  check (!read_activity (automatic, imported).edited
         && count_values (automatic, {}, collection_property::history)
                    .at ("auto applied")
                == 1);
  check (load_preset (automatic, demosaic_settings::name, "dual").values
         == row.params);
  std::println ("{} to {}, direct rejected, manual, automatic, undo, redo, "
                "reopen, style, reset",
                source.location.filename ().string (),
                destination.location.filename ().string ());
}
}

int
main (int argc, char **argv)
{
  cases::profile paths;
  _methods ();
  _choices ();
  const auto prepare = [&] (const char *name, bool xtrans)
    {
      auto path = paths.output / name;
      if (argc == 1)
        cases::write_mosaic (path, xtrans);
      else
        std::filesystem::copy_file (std::filesystem::path (argv[1]) / name,
                                    path);
      return prepare_import (path);
    };
  const auto canon = prepare (argc == 1 ? "bayer.dng" : "mire1.cr2", false);
  const auto fuji = prepare (argc == 1 ? "fuji.dng" : "xtransIV.raf", true);
  check (canon.defaults->input.kind == input_kind::bayer
         && fuji.defaults->input.kind == input_kind::xtrans);
  _history (paths, canon, fuji, amaze_dual, markesteijn_dual);
  _history (paths, fuji, canon, markesteijn_dual, rcd_dual);
}
