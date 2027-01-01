/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/lut3d/settings.h"
#include "ops/watermark/settings.h"
#include "session/prepare_import.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"

#include <format>
#include <fstream>

using namespace dt;
using namespace dt::cases;

static void
_modified (GtkWidget *button, const char *key)
{
  wait ([&] { return gtk_widget_get_width (button) > 0; });
  gtk_widget_grab_focus (button);
  gtk_test_widget_wait_for_draw (button);
  graphene_rect_t bounds;
  check (gtk_widget_compute_bounds (
      button, GTK_WIDGET (gtk_widget_get_root (button)), &bounds));
  auto *hit = gtk_widget_pick (GTK_WIDGET (gtk_widget_get_root (button)),
                               bounds.origin.x + bounds.size.width / 2,
                               bounds.origin.y + bounds.size.height / 2,
                               GTK_PICK_DEFAULT);
  check (hit && (hit == button || gtk_widget_is_ancestor (hit, button)));
  const auto scale = gtk_widget_get_scale_factor (button);
  send (std::format ("windowfocus --sync mousemove --window %1 {} {} keydown "
                     "{} click 1 keyup {}",
                     int ((bounds.origin.x + bounds.size.width / 2) * scale),
                     int ((bounds.origin.y + bounds.size.height / 2) * scale),
                     key, key));
}

static GtkWidget *
_tool (GtkWidget *box, const char *hint)
{
  auto *tool = find (
      box, [hint] (GtkWidget *w)
        { return !g_strcmp0 (gtk_widget_get_tooltip_text (w), hint); });
  check (tool);
  return tool;
}

int
main ()
{
  cases::profile paths;
  g_set_prgname ("darktable");
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.history", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  g_log_set_writer_func (cases::popup_log, nullptr, nullptr);
  g_object_set (gtk_settings_get_default (), "gtk-enable-animations", false,
                nullptr);
  cases::desktop d (app, paths.database);
  const auto photo = paths.output / "image.tif";
  write_chart (photo);
  const auto id = import_photos (d.store (), d.events (),
                                 std::array{ prepare_import (photo) })
                      .front ();
  wait ([&] { return !d.busy () && d.browse ().size () == 1; });
  check (d.open (id));
  wait ([&] { return !d.busy () && d.editor ()->current (); });
  check (d.panels ().reveal ("history"));
  auto *panel = d.panels ().widget ("history");
  wait ([&] { return button (panel, "0   original"); });
  auto image = d.editor ()->current ();
  auto &doc = image->document;
  const auto send = [&] (edit_command command)
    {
      check (image->actions.send (doc.editor.id (), std::move (command))
             == action_result::changed);
      return doc.editor.accepted ();
    };
  constexpr instance_id target{ 5 };
  send (add_default{ { target, exposure_settings{ 1 } } });
  const auto two = send (replace_settings{ target, exposure_settings{ 2 } });
  auto drag
      = image->actions.begin (doc.editor.id (), target, exposure_field::ev)
            .value ();
  send (set_exposure{ target, exposure_field::ev, 3, drag });
  check (!button (panel, "3   exposure"));
  const auto third = send (end_drag{ drag });
  auto *three = button (panel, "3   exposure");
  check (three && gtk_toggle_button_get_active (GTK_TOGGLE_BUTTON (three)));
  check (std::string_view (gtk_widget_get_tooltip_text (three))
             .contains ("2.000 EV -> 3.000 EV"));
  click (panel, "3   exposure");
  check (gtk_toggle_button_get_active (GTK_TOGGLE_BUTTON (three)));
  auto *second = button (panel, "2   exposure");
  check (gtk_widget_get_next_sibling (gtk_widget_get_parent (three))
         == gtk_widget_get_parent (second));
  wait ([&] { return !d.busy (); });
  _modified (second, "Shift_L");
  wait ([&] { return d.editor ()->panels ()->focused () == target; });
  check (doc.editor.accepted () == third);
  click (panel, "2   exposure");
  check (doc.editor.accepted () == two);
  auto *compress = button (panel, "compress history stack");
  wait ([&] { return !d.busy (); });
  _modified (compress, "Control_L");
  wait ([&] { return doc.editor.revisions ().size () < 4; });
  check (doc.editor.revisions ().size () == 3
         && doc.editor.accepted () == two);
  check (d.run ("undo") && doc.editor.revisions ().size () == 4);
  check (d.run ("redo") && doc.editor.revisions ().size () == 3);
  check (d.run ("undo") && doc.editor.revisions ().size () == 4);
  click (panel, "3   exposure");
  check (d.run ("undo") && doc.editor.accepted () == two);
  check (d.run ("redo") && doc.editor.accepted () == third
         && doc.editor.selected () == 3
         && doc.editor.revisions ().size () == 4);
  auto *restored = button (panel, "3   exposure");
  check (restored
         && gtk_toggle_button_get_active (GTK_TOGGLE_BUTTON (restored)));

  auto *compare
      = _tool (gtk_widget_get_parent (second),
               "compare the live edit with the image as it was at this step");
  auto *rotate
      = _tool (panel, "turn the split between left/right and top/bottom");
  check (!gtk_widget_get_sensitive (rotate));
  g_signal_emit_by_name (compare, "clicked");
  wait ([&] { return gtk_widget_get_sensitive (rotate) && !d.busy (); });
  g_signal_emit_by_name (rotate, "clicked");
  auto *layout = _tool (panel, "switch the shown snapshot between side by "
                               "side\nand an overlay with a split line");
  g_signal_emit_by_name (layout, "clicked");
  check (gtk_toggle_button_get_active (
      GTK_TOGGLE_BUTTON (_tool (d.editor ()->snapshots (), "side by side"))));
  check (doc.editor.accepted () == third);
  click (panel, "compress history stack");
  check (!gtk_widget_get_sensitive (rotate)
         && doc.editor.revisions ().size () == 2);
  check (doc.editor.accepted () == third && d.run ("undo")
         && doc.editor.revisions ().size () == 4);
  check (d.run ("redo") && doc.editor.accepted () == third);
  const auto table = paths.output / "look.cube";
  std::ofstream (table) << "LUT_3D_SIZE 2\n0 0 0\n1 0 0\n0 1 0\n1 1 0\n0 0 "
                           "1\n1 0 1\n0 1 1\n1 1 1\n";
  const auto lut = ops::read_lut3d (table);
  const auto asset = doc.own (lut.cube);
  const ops::lut3d_settings params{ .cube = asset,
                                    .level = lut.level,
                                    .filepath = "look.cube" };
  send (add_default{ { { 6 }, params } });
  send (replace_settings{ target, exposure_settings{ 4 } });
  const auto last = send (replace_settings{ target, exposure_settings{ 5 } });
  check (d.run ("history/compress history stack")
         && doc.editor.accepted () == last);
  check (doc.resources.assets.contains (asset));
  const auto preview
      = image->actions.begin (doc.editor.id (), target, exposure_field::ev)
            .value ();
  send (set_exposure{ target, exposure_field::ev, 6, preview });
  check (doc.editor.current () != last && doc.editor.accepted () == last);
  auto *create
      = _tool (panel, "create a style from the current history stack");
  g_signal_emit_by_name (create, "clicked");
  wait ([] { return window ("create style"); });
  auto *dialog = GTK_WIDGET (window ("create style"));
  auto *name = find (dialog, [] (GtkWidget *w) { return GTK_IS_ENTRY (w); });
  gtk_editable_set_text (GTK_EDITABLE (name), "look");
  click (dialog, "save");
  wait ([&] { return !style_names (d.store ()).empty (); });
  send (end_drag{ preview, true });
  const auto style = load_style (d.store (), "look");
  check (style.resources.assets.contains (asset)
         && style.fragment->stack.size () == 2);
  check (std::ranges::equal (style.resources.assets.at (asset).bytes (),
                             lut.cube.bytes ()));
  check (std::ranges::any_of (style.fragment->stack,
                              [] (const instance &item)
                                {
                                  return item.params.is<exposure_settings> ()
                                         && item.params.get ("ev") == 5;
                                }));
  // a past watermark needs its own metadata even when the live edit has none
  const auto row
      = std::format ("{}   watermark", doc.editor.revisions ().size ());
  constexpr instance_id mark{ 7 };
  send (add_default{ { mark, ops::watermark_settings{} } });
  const auto hidden = send (set_enabled{ mark, false });
  wait ([&] { return !d.busy (); });
  auto *earlier = button (panel, row.c_str ());
  check (earlier);
  auto *preview_mark
      = _tool (gtk_widget_get_parent (earlier),
               "compare the live edit with the image as it was at this step");
  g_signal_emit_by_name (preview_mark, "clicked");
  wait ([&] { return !d.busy (); });
  check (gtk_widget_get_sensitive (rotate) && d.editor ()->error ().empty ()
         && doc.editor.accepted () == hidden);
  g_signal_emit_by_name (preview_mark, "clicked");
  check (d.run ("undo") && d.run ("undo"));
  check (doc.editor.accepted () == last && d.show ("lighttable"));
  wait ([&] { return !d.busy () && d.view () == "lighttable"; });
  const auto old = read_document (d.store (), id);
  check (*old.root == *last && old.resources.assets.contains (asset));
  check (d.browse ().select ({ d.browse ().generation (), id }));
  check (d.run ("copy_history/compress"));
  const auto compact = read_document (d.store (), id);
  check (*compact.root == *last && compact.version.head != old.version.head);
  check (d.run ("catalog/undo")
         && find_version (d.store (), id)->head == old.version.head);
  check (d.run ("catalog/redo")
         && find_version (d.store (), id)->head == compact.version.head);
  wait ([&] { return !d.busy (); });
}
