/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/CAMERA/device.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/support/profile.h"
#include "ui/gtk_ffi.hpp"
#include "ui/libs/camera.hpp"

using namespace dt;
using namespace dt::cases;
using namespace std::chrono_literals;

namespace
{
constexpr auto title = "copy & import from camera";

void
_key (const char *key)
{
  send (std::format (
      "search --onlyvisible --name '^{}$' windowfocus --sync key {}", title,
      key));
}

GtkWidget *
_row (GtkWidget *dialog, const char *path)
{
  auto *name = find (dialog,
                     [path] (GtkWidget *w)
                       {
                         return GTK_IS_LABEL (w)
                                && !g_strcmp0 (
                                    gtk_label_get_text (GTK_LABEL (w)), path);
                       });
  check (name);
  return gtk_widget_get_parent (name);
}

GtkWidget *
_eye (GtkWidget *row)
{
  auto *eye
      = find (row, [] (GtkWidget *w) { return GTK_IS_TOGGLE_BUTTON (w); });
  check (eye);
  return eye;
}

GdkPaintable *
_image (GtkWidget *row)
{
  auto *picture = find (row, [] (GtkWidget *w) { return GTK_IS_PICTURE (w); });
  return picture ? gtk_picture_get_paintable (GTK_PICTURE (picture)) : nullptr;
}
}

int
main ()
{
  profile paths;
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.card_preview", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  const auto source = std::make_shared<camera::test::state> ();
  source->features = {};
  const auto devices = handoff_part ({}, camera::test::simulated (source));
  const auto all = desktop_parts ();
  std::vector<const part *> parts (all.begin (), all.end ());
  std::ranges::replace (parts, &dt::parts::handoff, &devices);
  settings_store settings (paths.config / "desktop.ini");
  settings.override ("ui/welcomed=1");
  settings.override ("backup/days=0");
  settings.set_text ("session", "base_directory_pattern",
                     paths.output.string ());
  settings.set_text ("session", "sub_directory_pattern", "card_$(JOBCODE)");
  settings.set_text ("plugins/session", "jobcode", "studio");

  desk d (app, { paths.database, settings, parts });
  wait ([&] { return !d.busy (); });
  check (d.panels ().reveal ("import"));
  auto *root = GTK_WIDGET (d.window ());
  auto press = [root] (const char *name)
    {
      wait (
          [&]
            {
              auto *w = button (root, name);
              return w && gtk_widget_is_sensitive (w);
            });
      click (root, name);
    };
  check (!button (root, title));
  press ("detect cameras");
  press ("mount camera");

  auto open = [&]
    {
      press (title);
      wait ([] { return window (title); });
      auto *dialog = window (title);
      check (gtk_window_get_modal (dialog)
             && gtk_window_get_transient_for (dialog) == d.window ());
      auto *body = GTK_WIDGET (dialog);
      wait ([&] { return gtk_widget_is_sensitive (button (body, title)); });
      gtk_test_widget_wait_for_draw (body);
      auto *target
          = find (body, [] (GtkWidget *w) { return GTK_IS_ENTRY (w); });
      check (target && gtk_editable_get_editable (GTK_EDITABLE (target)));
      check (std::string_view (gtk_editable_get_text (GTK_EDITABLE (target)))
             == "no_name");
      auto *rules
          = find (body, [] (GtkWidget *w) { return GTK_IS_EXPANDER (w); });
      check (rules);
      gtk_expander_set_expanded (GTK_EXPANDER (rules), true);
      for (const auto &value :
           { paths.output.string (), std::string ("card_$(JOBCODE)") })
        check (find (rules,
                     [&] (GtkWidget *w)
                       {
                         return GTK_IS_ENTRY (w)
                                && gtk_editable_get_text (GTK_EDITABLE (w))
                                       == value;
                       }));
      gtk_expander_set_expanded (GTK_EXPANDER (rules), false);
      return body;
    };

  auto *dialog = open ();
  check (!button (root, "tethered shoot"));
  auto *list
      = find (dialog, [] (GtkWidget *w) { return GTK_IS_LIST_VIEW (w); });
  check (list && !source->downloaded);
  auto *selected = gtk_list_view_get_model (GTK_LIST_VIEW (list));
  g_autoptr (GtkBitset) initial = gtk_selection_model_get_selection (selected);
  check (gtk_bitset_get_size (initial) == 3);
  click (dialog, "select none");
  check (!gtk_widget_is_sensitive (button (dialog, title)));
  _key ("KP_Enter Tab");
  wait ([]
          { return window (title) && gtk_window_get_focus (window (title)); });
  check (!source->downloaded);
  click (dialog, "select all");
  auto *first = _row (dialog, "/DCIM/photo.ppm");
  auto *other = _row (dialog, "/DCIM/other.ppm");
  source->block_file = true;
  g_signal_emit_by_name (_eye (first), "clicked");
  check (source->entered.try_acquire_for (2s));
  check (!gtk_widget_is_sensitive (button (dialog, title)));
  check (!gtk_selection_model_is_selected (selected, 0)
         && !gtk_selection_model_is_selected (selected, 1)
         && gtk_selection_model_is_selected (selected, 2));
  gtk_selection_model_select_item (selected, 1, true);
  source->proceed.release ();
  wait ([&] { return _image (first); });
  check (GDK_IS_TEXTURE (_image (first)) && !_image (other));
  check (gtk_selection_model_is_selected (selected, 1));
  auto *third = _row (dialog, "/DCIM/external.ppm");
  auto *all_files = _eye (dialog);
  check (!gtk_widget_is_ancestor (all_files, list));
  g_signal_emit_by_name (all_files, "clicked");
  wait ([&] { return _image (first) && _image (other) && _image (third); });
  check (gtk_selection_model_is_selected (selected, 1));
  g_signal_emit_by_name (all_files, "clicked");
  check (!_image (first) && !_image (other) && !_image (third));
  auto stale = gtk::hold (button (dialog, title));
  _key ("Escape");
  wait ([] { return !window (title); });
  g_signal_emit_by_name (stale.get (), "clicked");
  check (source->downloaded == 3 && !d.browse ().size ());

  dialog = open ();
  first = _row (dialog, "/DCIM/photo.ppm");
  check (!_image (first));
  source->block_file = true;
  g_signal_emit_by_name (_eye (first), "clicked");
  check (source->entered.try_acquire_for (2s));
  _key ("Escape");
  wait ([] { return !window (title); });
  check (!gtk_widget_is_sensitive (button (root, title)));
  source->proceed.release ();
  dialog = open ();
  check (!_image (_row (dialog, "/DCIM/photo.ppm")));
  check (source->downloaded == 4 && std::filesystem::is_empty (paths.output));
  click (dialog, "cancel");
  wait ([] { return !window (title); });
  send ("windowfocus --sync key t");
  wait ([&] { return posted (d, "not connected or not mounted"); });
  check (d.view () == "lighttable");
  press ("unmount camera");
  wait ([&] { return source->closed == 1; });
  source->features = { true, true };
  press ("mount camera");
  dialog = open ();
  list = find (dialog, [] (GtkWidget *w) { return GTK_IS_LIST_VIEW (w); });
  selected = gtk_list_view_get_model (GTK_LIST_VIEW (list));
  gtk_selection_model_unselect_item (selected, 2);
  check (gtk_widget_grab_focus (list));
  stale = gtk::hold (button (dialog, title));
  std::vector<std::string> views;
  auto trace = d.actions ().add ({ "test/observe-visit",
                                   "observe view",
                                   [&] (const action_call &)
                                     { views.emplace_back (d.view ()); },
                                   {},
                                   { { GDK_KEY_F8 } } });
  source->block_file = true;
  _key ("Return");
  wait ([] { return !window (title); });
  g_signal_emit_by_name (stale.get (), "clicked");
  wait ([&] { return source->downloaded == 5; });
  check (source->entered.try_acquire_for (2s));
  check (!gtk_widget_is_sensitive (button (root, "tethered shoot")));
  send ("windowfocus --sync key t F8 l F8");
  wait ([&] { return views.size () == 2; });
  source->proceed.release ();
  wait ([&] { return d.browse ().size () == 2; });
  check (views.at (0) == "lighttable" && views.at (1) == "lighttable");
  check (posted (d, "camera import in progress"));
  const auto receipt
      = "2/2 imported to " + (paths.output / "card_no_name").string ();
  wait ([&] { return posted (d, receipt); });
  check (d.messages ().history ().back ().text == receipt);
  check (d.messages ().history ().back ().level == severity::note);
  check (source->downloaded == 6 && !source->clicks && !source->frames);
  for (const auto color : { 180, 222 })
    {
      const auto ids
          = source_versions (d.store (), camera::test::swatch (color).id ());
      check (ids.size () == 1);
      const auto saved = version_location (d.store (), ids.front ());
      check (saved && saved->parent_path () == paths.output / "card_no_name");
    }
  check (
      source_versions (d.store (), camera::test::swatch (50).id ()).empty ());
  dialog = open ();
  source->block_file = true;
  g_signal_emit_by_name (_eye (_row (dialog, "/DCIM/photo.ppm")), "clicked");
  check (source->entered.try_acquire_for (2s));
  check (d.show ("tethering"));
  wait ([] { return !window (title); });
  source->proceed.release ();
  wait ([&] { return d.view () == "tethering" && !d.busy (); });
  check (!source->frames && !source->finder);
  send ("windowfocus --sync key l");
  wait ([&] { return d.view () == "lighttable"; });
  check (d.panels ().reveal ("import"));
  dialog = open ();
  _key ("KP_Enter");
  wait (
      [&]
        {
          return posted (d, "1/3 imported - file already imported or skipped");
        });
  check (d.messages ().history ().back ().level == severity::warning);
  wait ([&] { return d.browse ().size () == 3; });
  dialog = open ();
  source->block_file = true;
  click (dialog, title);
  wait ([&] { return source->downloaded == 11; });
  check (source->entered.try_acquire_for (2s));
  press ("unmount camera");
  check (posted (d, "camera import canceled"));
  source->proceed.release ();
  wait ([&] { return source->closed == 2; });
  check (d.browse ().size () == 3 && !posted (d, "3/3 imported to "));
  press ("mount camera");
  dialog = open ();
  source->lose_download = true;
  g_signal_emit_by_name (_eye (_row (dialog, "/DCIM/other.ppm")), "clicked");
  wait ([&] { return !window (title) && source->closed == 3; });
  check (!button (root, title)
         && posted (d, "unplugged during file transfer"));
  check (d.browse ().size () == 3 && source->downloaded == 12);
  press ("detect cameras");
  press ("mount camera");
  dialog = open ();
  click (dialog, title);
  wait (
      [&]
        {
          return posted (d, "0/3 imported - unplugged during file transfer");
        });
  check (d.messages ().history ().back ().level == severity::warning);
  check (d.browse ().size () == 3 && source->downloaded == 13);
  check (settings.text ("plugins/session", "jobcode") == "studio");
  send ("windowfocus --sync key ctrl+q");
  wait ([&] { return !d.window (); });
}
