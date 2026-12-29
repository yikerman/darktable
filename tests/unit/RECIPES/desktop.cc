/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/edit_presets.h"
#include "ops/overlay/settings.h"
#include "session/jobs/library_jobs.hpp"
#include "session/prepare_import.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/RECIPES/menu.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/presets.hpp"

using namespace dt;
using namespace dt::cases;

static GtkCheckButton *
_option (GtkWidget *dialog, const char *label)
{
  auto *widget = find (
      dialog,
      [&] (GtkWidget *w)
        {
          return GTK_IS_CHECK_BUTTON (w)
                 && (!g_strcmp0 (label, gtk_check_button_get_label (
                                            GTK_CHECK_BUTTON (w)))
                     || !g_strcmp0 (label, gtk_widget_get_tooltip_text (w)));
        });
  check (widget);
  return GTK_CHECK_BUTTON (widget);
}

int
main ()
{
  cases::profile paths;
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.recipes", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  cases::desktop d (app, paths.database);
  const auto first = paths.output / "first.tif",
             second = paths.output / "second.tif";
  write_chart (first, 1);
  write_chart (second, 2);
  auto a = prepare_import (first);
  a.metadata["model"] = "specific";
  a.metadata["baseline_exposure"] = ".25";
  a.metadata["exif_make"] = "source maker";
  a.metadata["exif_model"] = "source model";
  save_preset (
      d.store (), "raise", { exposure_settings{ 2 }, { "ev" } }, {},
      { .automatic = true, .conditions = { { "model", "specific" } } });
  const auto ids = import_photos (d.store (), d.events (),
                                  std::array{ a, prepare_import (second) });
  auto &browse = d.browse ();
  wait ([&] { return !d.busy () && browse.size () == 2; });
  const auto select = [&] (version_id id)
    { check (browse.select ({ browse.generation (), id })); };
  const auto read
      = [&] { return read_document (d.store (), ids.back ()).root; };
  select (ids.front ());
  check (d.panels ().reveal ("copy_history"));
  auto *history = d.panels ().widget ("copy_history");
  wait ([&] { return gtk_widget_get_mapped (history); });
  check (d.shortcut (GDK_KEY_c, GDK_CONTROL_MASK));
  const auto paste = d.actions ().find ("copy_history/paste");
  check (!paste->enabled ({ d, d.targets () }));
  select (ids.back ());
  check (paste->enabled ({ d, d.targets () }));
  (void)transfer_metadata (d.store (), d.events (), std::array{ ids.back () },
                           ids.front (), { .metadata = true }, true);
  const auto metadata = effective_metadata (d.store (), ids.back ());
  check (!metadata.contains ("exif_make") && !metadata.contains ("exif_model")
         && !metadata.contains ("baseline_exposure"));
  check (find_version (d.store (), ids.front ())->source
         == a.defaults->source);
  wait ([&] { return !d.busy (); });
  check (read ()->stack.empty ());
  check (browse.select ({ browse.generation (), ids.front () },
                        selection_mode::toggle));
  const auto initial = find_version (d.store (), ids.front ())->head;
  check (d.shortcut (GDK_KEY_v, GDK_CONTROL_MASK));
  check (find_version (d.store (), ids.front ())->head == initial);
  select (ids.back ());
  wait ([&] { return !d.busy (); });
  check (read ()->stack.front ().params.get ("ev") == 2);
  check (d.run ("catalog/undo") && read ()->stack.empty ());
  check (d.run ("catalog/redo") && read ()->stack.size () == 1);
  check (d.panels ().reveal ("styles"));
  auto *styles = d.panels ().widget ("styles");
  wait ([&] { return button (styles, "create..."); });
  check (browse.select ({ browse.generation (), ids.front () },
                        selection_mode::toggle));
  click (styles, "create...");
  wait ([] { return window ("create style"); });
  auto *dialog = GTK_WIDGET (window ("create style"));
  auto *entry = find (dialog, [] (GtkWidget *w) { return GTK_IS_ENTRY (w); });
  check (entry);
  gtk_editable_set_text (GTK_EDITABLE (entry), "saved look");
  auto *order = _option (dialog, "module order");
  auto *reset = _option (dialog, "reset exposure raise");
  auto *include = _option (dialog, "exposure raise");
  check (gtk_check_button_get_active (order)
         && !gtk_check_button_get_active (reset));
  click (dialog, "select none");
  check (!gtk_check_button_get_active (order));
  gtk_check_button_set_active (order, true);
  click (dialog, "save");
  check (window ("create style") && style_names (d.store ()).empty ());
  gtk_check_button_set_active (reset, true);
  check (gtk_check_button_get_active (include));
  gtk_check_button_set_active (include, false);
  check (!gtk_check_button_get_active (reset));
  gtk_check_button_set_active (reset, true);
  click (dialog, "save");
  wait (
      [&]
        {
          return !d.busy ()
                 && style_names (d.store ())
                        == std::vector<std::string>{ "saved look" };
        });
  wait ([] { return window ("create style"); });
  click (GTK_WIDGET (window ("create style")), "cancel");
  select (ids.back ());
  auto *list = GTK_LIST_BOX (
      find (styles, [] (GtkWidget *w) { return GTK_IS_LIST_BOX (w); }));
  wait ([&] { return gtk_list_box_get_row_at_index (list, 0); });
  gtk_list_box_select_row (list, gtk_list_box_get_row_at_index (list, 0));
  check (gtk_widget_get_has_tooltip (
      GTK_WIDGET (gtk_list_box_get_row_at_index (list, 0))));
  click (styles, "apply");
  check (read ()->stack.size () == 2
         && read ()->stack.back ().params.get ("ev") == 0);
  check (d.run ("catalog/undo") && read ()->stack.size () == 1);
  wait ([&] { return !d.busy (); });
  const auto before_edit = read_document (d.store (), ids.back ());
  auto revised = *before_edit.root;
  revised.stack.front ().params = exposure_settings{ 3 };
  check (save_revision (d.store (), d.events (), before_edit.version,
                        checked (validate_order (revised)),
                        before_edit.resources)
             .has_value ());
  wait ([&] { return !d.busy (); });
  const auto edit_saved = [&]
    {
      gtk_list_box_select_row (list, gtk_list_box_get_row_at_index (list, 0));
      click (styles, "edit...");
      wait ([] { return window ("edit style"); });
      return GTK_WIDGET (window ("edit style"));
    };
  dialog = edit_saved ();
  order = _option (dialog, "module order");
  reset = _option (dialog, "reset exposure raise");
  check (gtk_check_button_get_active (order)
         && gtk_check_button_get_active (reset));
  gtk_check_button_set_active (order, false);
  gtk_check_button_set_active (reset, false);
  gtk_check_button_set_active (_option (dialog, "update exposure raise"),
                               true);
  check (!gtk_check_button_get_active (_option (dialog, "exposure raise")));
  click (dialog, "save");
  const auto updated = load_style (d.store (), "saved look");
  check (updated.fragment->stack.front ().params.get ("ev") == 3
         && updated.fragment.choices () == fragment_choices{});
  wait ([&] { return !d.busy (); });
  dialog = edit_saved ();
  gtk_check_button_set_active (_option (dialog, "update module order"), true);
  gtk_check_button_set_active (_option (dialog, "reset exposure raise"), true);
  check (
      gtk_check_button_get_active (_option (dialog, "update exposure raise")));
  click (dialog, "save");
  const auto choices
      = load_style (d.store (), "saved look").fragment.choices ();
  check (choices.reset.size () == 1 && choices.order.size () == 1);

  wait ([&] { return !d.busy (); });
  select (ids.front ());
  click (history, "selective copy...");
  wait ([] { return window ("select parts to copy"); });
  dialog = GTK_WIDGET (window ("select parts to copy"));
  gtk_check_button_set_active (_option (dialog, "reset exposure raise"), true);
  click (dialog, "ok");
  select (ids.back ());
  wait ([&] { return !d.busy (); });
  click (history, "paste");
  check (read ()->stack.size () == 2
         && read ()->stack.back ().params.get ("ev") == 0);
  check (d.run ("catalog/undo"));
  wait ([&] { return !d.busy (); });
  click (history, "selective paste...");
  wait ([] { return window ("select parts to paste"); });
  dialog = GTK_WIDGET (window ("select parts to paste"));
  reset = _option (dialog, "reset exposure raise");
  check (gtk_check_button_get_active (reset));
  gtk_check_button_set_active (reset, false);
  gtk_check_button_set_active (_option (dialog, "module order"), false);
  click (dialog, "append");
  check (read ()->stack.size () == 2
         && read ()->stack.back ().params.get ("ev") == 2);
  check (d.run ("catalog/undo"));
  wait ([&] { return !d.busy (); });
  check (d.run ("copy_history/discard"));
  wait ([] { return window ("discard history"); });
  click (GTK_WIDGET (window ("discard history")), "yes");
  wait ([&] { return !d.busy () && read ()->stack.empty (); }, 12);
  check (d.run ("catalog/undo") && read ()->stack.size () == 1);
  wait ([&] { return !d.busy (); });

  const auto source = read_document (d.store (), ids.front ());
  const auto ref = source.version.head.value ();
  auto available = source.resources;
  available.revisions.emplace (ref, source.root);
  const auto layer = checked (validate_fragment (
      { { { { 41 }, overlay_settings{ { ref, {} } } } }, {} }));
  save_style (d.store (), "layer", layer, available);
  const auto style = load_style (d.store (), "layer");
  check (d.open (ids.back ()));
  wait ([&] { return !d.busy () && d.editor ()->current (); });
  auto image = d.editor ()->current ();
  auto &doc = image->document;
  const auto before = doc.editor.current ();
  const auto apply = [&]
    {
      apply_parts (d, { doc.version () }, { &style, 1 }, paste_mode::append);
    };
  const auto untouched = [&]
    {
      check (doc.editor.current () == before
             && !doc.resources.originals.contains (source.version.source)
             && !doc.resources.revisions.contains (ref));
    };
  untouched ();
  apply ();
  check (d.editor ()->panels ()->loading_recipe ());
  d.editor ()->panels ()->cancel_recipe ();
  wait ([&] { return !d.busy (); });
  untouched ();

  apply ();
  const auto session = doc.editor.id ();
  check (image->actions.send (session,
                              set_enabled{ before->stack.front ().id, false })
         == action_result::changed);
  check (image->actions.send (session, undo{}) == action_result::changed);
  wait ([&] { return !d.busy (); });
  untouched ();

  const auto moved = paths.output / "offline.tif";
  std::filesystem::rename (first, moved);
  apply ();
  wait ([&] { return !d.busy () && posted (d, "original is offline"); });
  untouched ();
  std::filesystem::rename (moved, first);

  apply ();
  wait ([&] { return !d.busy (); });
  check (doc.resources.originals.at (source.version.source).has_value ());
  check (doc.editor.current ()->stack.back ().params.name == "overlay");
  check (d.editor ()->error ().empty ());
  check (image->actions.send (doc.editor.id (), undo{})
             == action_result::changed
         && doc.editor.current () == before);
  wait ([&] { return !d.busy (); });
}
