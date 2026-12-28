/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/activity.h"
#include "catalog/edit_presets.h"
#include "codecs/input.h"
#include "ops/overlay/settings.h"
#include "session/prepare_import.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/RECIPES/menu.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/module_header.hpp"
#include "ui/masks/options.hpp"

using namespace dt;
using namespace dt::cases;

namespace
{
void
_reset (desk &d, const char *name)
{
  auto *title = button (GTK_WIDGET (d.window ()), name);
  check (title);
  d.panels ().menu (name, title);
  auto *menu
      = find (title, [] (GtkWidget *w) { return GTK_IS_POPOVER_MENU (w); });
  check (menu && activate_preset (GTK_POPOVER (menu), "reset"));
}

void
_answer (const char *title, const char *choice)
{
  wait ([&] { return window (title); });
  click (GTK_WIDGET (window (title)), choice);
}

void
_styles (desk &d)
{
  const auto warm = checked (
      validate_fragment ({ { { { 1 }, exposure_settings{ 1 } } }, {} }));
  const auto cool = checked (
      validate_fragment ({ { { { 1 }, exposure_settings{ -1 } } }, {} }));
  save_style (d.store (), "warm", warm);
  save_style (d.store (), "tones|cool", cool);
  check (d.panels ().reveal ("styles"));
  auto *panel = d.panels ().widget ("styles");
  auto *search
      = find (panel, [] (GtkWidget *w) { return GTK_IS_SEARCH_ENTRY (w); });
  auto *list = GTK_LIST_BOX (
      find (panel, [] (GtkWidget *w) { return GTK_IS_LIST_BOX (w); }));
  gtk_editable_set_text (GTK_EDITABLE (search), "warm");
  wait (
      [&]
        {
          return gtk_list_box_get_row_at_index (list, 0)
                 && !gtk_list_box_get_row_at_index (list, 1);
        });
  d.panels ().expand ("styles", false);
  _reset (d, "styles");
  _answer ("remove styles?", "no");
  check (style_names (d.store ()).size () == 2);

  // replacing a style during confirmation invalidates the whole deletion
  _reset (d, "styles");
  save_style (d.store (), "warm", cool, {}, {}, "warm");
  _answer ("remove styles?", "yes");
  check (style_names (d.store ()).size () == 2
         && *load_style (d.store (), "warm").fragment == *cool);
  _reset (d, "styles");
  save_style (d.store (), "later", warm);
  _answer ("remove styles?", "yes");
  check (style_names (d.store ()) == std::vector<std::string>{ "later" });
  _reset (d, "styles");
  _answer ("remove style?", "no");
  d.settings ().set_text ("plugins/lighttable/style",
                          "ask_before_delete_style", "0");
  _reset (d, "styles");
  check (style_names (d.store ()).empty () && !window ("remove style?"));
  d.settings ().set_text ("plugins/lighttable/style",
                          "ask_before_delete_style", "1");
  _reset (d, "styles");
  check (!window ("remove styles?"));
  check (preset_names (d.store (), "exposure")
         == std::vector<std::string>{ "warm" });
  save_style (d.store (), "for next view", cool);
}

void
_classification (desk &d, version_id version, std::string_view expected)
{
  auto reader = catalog_store::read_only (d.store ().file ());
  const auto counts = count_values (reader, {}, collection_property::history);
  check (counts.size () == 1 && counts.begin ()->first == expected);
  check (read_activity (reader, version).edited == (expected == "altered"));
}

void
_history (desk &d, version_id version)
{
  constexpr auto prompt = "delete image's history?";
  const auto open = [&]
    {
      check (d.open (version));
      wait ([&] { return !d.busy () && d.editor ()->current (); });
      return d.editor ()->current ();
    };
  auto image = open ();
  const auto send = [&] (edit_command command)
    {
      auto &editor = image->document.editor;
      check (image->actions.send (editor.id (), std::move (command))
             == action_result::changed);
      return editor.accepted ();
    };
  const auto initial = image->document.editor.accepted ();
  check (initial->stack.size () == 1
         && initial->stack.front ().params.get ("ev") == 1);
  auto &live = image->document.editor;
  const auto refused = [&] (const valid_edit &before, const valid_edit &next)
    {
      check (image->actions.send (live.id (),
                                  discard_history{ before, { next, false } })
             == action_result::rejected);
      check (live.accepted () == initial && live.revisions ().size () == 1);
    };
  auto foreign = *initial;
  foreign.source.bytes.front () ^= 1;
  refused (initial, checked (validate_order (std::move (foreign))));
  refused (checked (validate_order (*initial)), initial);
  const auto id = initial->stack.front ().id;
  const auto drag = image->actions.begin (live.id (), id).value ();
  refused (initial, initial);
  check (image->actions.send (live.id (), end_drag{ drag, true })
         == action_result::unchanged);

  auto expected = *initial;
  expected.stack.front ().name = "warm";
  const auto profile = builtin_icc (DT_COLORSPACE_DISPLAY_P3);
  expected.output
      = { DT_COLORSPACE_FILE, "", DT_INTENT_RELATIVE_COLORIMETRIC, 1, 203 };
  expected.output_profile = image->document.own (profile);
  send (set_colors{
      { .working = DT_COLORSPACE_PROPHOTO_RGB,
        .output = output_color{ expected.output, profile.id () } } });
  constexpr mask_id shape{ 19 };
  const auto masked = send (set_masks{
      id, shape, { { shape, { id, ellipse{ { .4f, .5f }, .1f, .2f } } } } });
  d.settings ().set (masks::position, int (masks::placement::canvas));
  d.editor ()->configure_masks ();
  check (d.editor ()->panels ()->focus (id));
  auto *dock = find (d.editor ()->widget (),
                     [] (GtkWidget *w)
                       {
                         return !g_strcmp0 (gtk_widget_get_name (w),
                                            "masks-docked-panel");
                       });
  check (dock);
  const auto visible = [&] { return gtk_widget_get_mapped (dock); };
  wait (visible);
  _reset (d, "history");
  _answer (prompt, "no");
  check (visible ());
  check (image->document.editor.accepted () == masked);

  _reset (d, "history");
  const auto changed = send (replace_settings{ id, exposure_settings{ 2 } });
  _answer (prompt, "yes");
  check (live.accepted () == changed && live.revisions ().size () == 4);
  send (undo{});
  _reset (d, "history");
  _answer (prompt, "yes");
  check (live.revisions ().size () == 1 && *live.accepted () == expected);
  wait ([&] { return !visible (); });
  check (!d.settings ().get (masks::folded));
  check (send (undo{}) == masked && live.selected () == 2
         && live.revisions ().back () == changed);
  wait (visible);
  check (*send (redo{}) == expected);
  wait ([&] { return !d.busy (); });
  check (visible () && send (undo{}) == masked);

  d.settings ().set (masks::always, true);
  d.editor ()->configure_masks ();
  _reset (d, "history");
  _answer (prompt, "yes");
  check (visible () && send (undo{}) == masked);
  d.settings ().set (masks::always, false);
  d.settings ().set (masks::folded, true);
  d.editor ()->configure_masks ();
  _reset (d, "history");
  _answer (prompt, "yes");
  check (send (undo{}) == masked);
  wait ([&] { return !d.busy (); });
  check (!visible () && d.settings ().get (masks::folded));

  check (d.show ("lighttable"));
  wait ([&] { return !d.editor (); });
  _reset (d, "styles");
  _answer ("remove style?", "yes");
  check (style_names (d.store ()).empty ());
  image = open ();
  auto &editor = image->document.editor;
  check (*editor.accepted () == *masked && editor.revisions ().size () == 1);
  save_preset (d.store (), "warm", { exposure_settings{ -1 }, { "ev" } }, {},
               { .automatic = true }, "warm");
  d.settings ().set (automatic_name, false);
  expected.stack.front ().params.patch ({ { "ev", -1.f } });
  expected.stack.front ().name.clear ();
  d.settings ().set_text ("storage", "ask_before_discard", "0");
  _reset (d, "history");
  check (!window (prompt) && editor.revisions ().size () == 1
         && *editor.accepted () == expected);
  check (*send (undo{}) == *masked && *send (redo{}) == expected);
  const auto unnamed = editor.accepted ();
  partial_settings manual{ exposure_settings{ -1 }, { "ev" } };
  manual.edited_name = "sky";
  save_preset (d.store (), "warm", manual, {}, { .automatic = true }, "warm");
  _reset (d, "history");
  const auto &item = editor.accepted ()->stack.front ();
  check (item.name_edited && item.name == "sky");
  check (send (undo{}) == unnamed);
  d.settings ().set (automatic_name, true);
  check (d.show ("lighttable"));
  wait ([&] { return !d.editor (); });
  const auto saved = read_document (d.store (), version);
  check (*saved.root == expected
         && saved.resources.assets.at (profile.id ()) == profile);
  _classification (d, version, "auto applied");
  check (!read_activity (d.store (), version).changed);
}

void
_layers (desk &d, version_id version, const std::filesystem::path &file)
{
  write_chart (file, 2);
  const auto layer = import_photos (d.store (), d.events (),
                                    std::array{ prepare_import (file) })
                         .front ();
  auto source = read_document (d.store (), layer);
  const auto ref = source.version.head.value ();
  source.resources.revisions.emplace (ref, source.root);
  save_preset (d.store (), "layer",
               { overlay_settings{ { ref, {} } }, { "source", "layer" } },
               source.resources, { .automatic = true });
  check (d.open (version));
  wait ([&] { return !d.busy () && d.editor ()->current (); });
  auto image = d.editor ()->current ();
  auto &doc = image->document;
  const auto before = doc.editor.accepted ();
  check (!doc.resources.originals.contains (source.version.source));
  _reset (d, "history");
  check (doc.editor.accepted () == before
         && d.editor ()->panels ()->loading_recipe ());
  check (image->actions.send (doc.editor.id (),
                              replace_settings{ before->stack.front ().id,
                                                exposure_settings{ -2 } })
         == action_result::changed);
  const auto changed = doc.editor.accepted ();
  wait ([&] { return !d.busy (); });
  check (doc.editor.accepted () == changed
         && !doc.resources.revisions.contains (ref));

  _reset (d, "history");
  wait ([&] { return !d.busy (); });
  const auto reset = doc.editor.accepted ();
  check (reset->stack.size () == 2 && doc.editor.revisions ().size () == 1
         && doc.resources.originals.at (source.version.source).has_value ()
         && *doc.resources.revisions.at (ref) == *source.root
         && d.editor ()->error ().empty ());
  check (d.run ("undo") && doc.editor.accepted () == changed);
  check (d.show ("lighttable"));
  wait ([&] { return !d.editor (); });
}

void
_checkpoints (desk &d, version_id version)
{
  auto doc = document_session::open (d.store (), version);
  edit_actions actions (doc.editor, d.events ());
  const auto send = [&] (edit_command command)
    {
      check (actions.send (doc.editor.id (), std::move (command))
             == action_result::changed);
      return doc.editor.accepted ();
    };
  const auto save = [&] (std::string_view expected)
    {
      check (doc.save (d.store (), d.events ()));
      _classification (d, version, expected);
      check (*read_document (d.store (), version).root
             == *doc.editor.accepted ());
    };
  const auto automatic = doc.editor.accepted ();
  auto fresh = *automatic;
  fresh.stack.clear ();
  const auto basic = checked (validate_order (std::move (fresh)));

  // the first save can already include another edit and a compression
  send (discard_history{ automatic, { basic, false } });
  check (actions.send (doc.editor.id (),
                       discard_history{ basic, { basic, false } })
         == action_result::unchanged);
  const auto id = automatic->stack.front ().id;
  send (add_default{ { id, exposure_settings{ 2 } } });
  send (replace_settings{ id, exposure_settings{ 3 } });
  send (history_edit::compress);
  save ("altered");
  send (undo{});
  send (undo{});
  check (send (undo{}) == basic);
  save ("basic");
  check (send (undo{}) == automatic);
  save ("auto applied");
  check (send (redo{}) == basic);
  save ("basic");

  // undo the second discard while its save is in flight
  send (discard_history{ basic, { automatic, true } });
  const auto writing = doc.capture_save ();
  check (send (undo{}) == basic);
  const auto stored = commit_save (d.store (), writing);
  check (stored && doc.acknowledge (writing, *stored, d.events ())
         && doc.unsaved ());
  _classification (d, version, "auto applied");
  save ("basic");
  check (send (redo{}) == automatic);
  save ("auto applied");

  // equal edits can come from different defaults
  send (discard_history{ automatic, { automatic, false } });
  save ("basic");
  check (send (undo{}) == automatic);
  save ("auto applied");
}

void
_conflict (desk &d, version_id version)
{
  auto &store = d.store ();
  auto &events = d.events ();
  auto doc = document_session::open (store, version);
  const auto automatic = doc.editor.accepted ();
  check (doc.editor.reset_history ({ automatic, true }) == edit_result::changed
         && doc.save (store, events));
  auto manual = *automatic;
  manual.stack.front ().params.patch ({ { "ev", 2.f } });
  check (doc.editor.apply (checked (validate_order (std::move (manual))))
         == edit_result::changed);
  const auto writing = doc.capture_save ();

  // the competing version has a different baseline when the save branches
  auto rival = document_session::open (store, version);
  auto blank = *automatic;
  blank.stack.clear ();
  check (rival.editor.reset_history (
             { checked (validate_order (std::move (blank))), false })
             == edit_result::changed
         && rival.save (store, events));
  check (!commit_save (store, writing));
  const auto branch = save_apart (store, writing);
  check (branch && branch->id != version
         && doc.acknowledge (writing, *branch, events));
  check (read_activity (store, branch->id).edited && doc.editor.undo ()
         && doc.save (store, events)
         && !read_activity (store, branch->id).edited);
  check (read_document (store, version).version.head == rival.version ().head);
  wait ([&] { return !d.busy (); });
}
}

int
main ()
{
  cases::profile paths;
  g_set_prgname ("darktable");
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.resets", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  g_log_set_writer_func (cases::popup_log, nullptr, nullptr);
  g_object_set (gtk_settings_get_default (), "gtk-enable-animations", false,
                nullptr);
  cases::desktop d (app, paths.database);
  const auto file = paths.output / "image.tif";
  write_chart (file);
  save_preset (d.store (), "warm", { exposure_settings{ 1 }, { "ev" } }, {},
               { .automatic = true });
  const auto version = import_photos (d.store (), d.events (),
                                      std::array{ prepare_import (file) })
                           .front ();
  wait ([&] { return !d.busy () && d.browse ().size () == 1; });
  _styles (d);
  _history (d, version);
  _checkpoints (d, version);
  _layers (d, version, paths.output / "layer.tif");
  _conflict (d, version);
}
