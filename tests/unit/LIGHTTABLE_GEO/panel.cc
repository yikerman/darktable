/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/prepare_import.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/libs/geotagging.hpp"

#include <format>
#include <fstream>

using namespace dt;
using namespace dt::cases;

static GtkWidget *
_label (GtkWidget *root, const char *text)
{
  return find (root,
               [text] (GtkWidget *w)
                 {
                   return GTK_IS_LABEL (w)
                          && !g_strcmp0 (text,
                                         gtk_label_get_text (GTK_LABEL (w)));
                 });
}

static GtkWidget *
_tip (GtkWidget *root, const char *text)
{
  auto *result = find (
      root, [text] (GtkWidget *w)
        { return !g_strcmp0 (text, gtk_widget_get_tooltip_text (w)); });
  check (result);
  return result;
}

static void
_choose (const std::filesystem::path &path)
{
  wait ([] { return window ("open GPX file"); });
  auto *chooser = window ("open GPX file");
  gtk_test_widget_wait_for_draw (GTK_WIDGET (chooser));
  send ("search --onlyvisible --name '^open GPX file$' windowfocus --sync key "
        "ctrl+l");
  wait ([&] { return GTK_IS_EDITABLE (gtk_window_get_focus (chooser)); });
  gtk_editable_set_text (GTK_EDITABLE (gtk_window_get_focus (chooser)),
                         path.c_str ());
  int status;
  check (g_spawn_command_line_sync ("xdotool key Return", nullptr, nullptr,
                                    &status, nullptr)
         && status == 0);
  wait ([] { return window ("GPX file track segments"); });
}

int
main ()
{
  cases::profile paths;
  g_log_set_writer_func (popup_log, nullptr, nullptr);
  g_set_prgname ("darktable");
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.geo", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  const auto a = paths.output / "a.tif", b = paths.output / "b.tif",
             gpx = paths.output / "walk.gpx";
  write_chart (a);
  write_chart (b, 3);
  auto first = prepare_import (a), second = prepare_import (b);
  first.initial.metadata.erase ("capture_time");
  first.metadata["capture_time"] = "2020-08-09T10:00:03";
  second.initial.metadata.erase ("capture_time");
  second.metadata["capture_time"] = "2020-08-09T10:00:23";
  std::ofstream (gpx) << R"(<gpx><trk><name>walk</name>
  <trkseg><trkpt lat="0" lon="3"><time>2020-08-09T08:00:00Z</time></trkpt>
  <trkpt lat="0" lon="5"><time>2020-08-09T08:00:10Z</time></trkpt></trkseg>
  <trkseg><trkpt lat="0" lon="7"><time>2020-08-09T08:00:20Z</time></trkpt>
  <trkpt lat="0" lon="9"><time>2020-08-09T08:00:30Z</time></trkpt></trkseg></trk></gpx>)";
  geo::photographs final;
  {
    cases::desktop d (app, paths.database, paths.home / "desktop.ini");
    auto &store = d.store ();
    auto &browse = d.browse ();
    const auto ids
        = import_photos (store, d.events (), std::array{ first, second });
    wait ([&] { return browse.size () == 2 && !d.busy (); });
    auto photos = [&] { return geo::read_photos (store); };
    const auto original = photos ();
    auto select = [&] (version_id id)
      {
        check (browse.select ({ browse.generation (), id }));
        d.panels ().update ();
      };
    select (ids[0]);
    auto reveal = [&]
      {
        check (d.panels ().reveal ("geotagging"));
        auto *panel = d.panels ().widget ("geotagging");
        wait (
            [&]
              {
                return gtk_widget_get_mapped (panel)
                       && gtk_revealer_get_child_revealed (
                           GTK_REVEALER (gtk_widget_get_parent (panel)));
              });
        return panel;
      };
    std::vector<std::string> names;
    for (const auto &entry : d.panels ().entries ())
      if (entry.shown && entry.spec->side == panel_side::right)
        names.emplace_back (entry.spec->name);
    const std::array<std::string, 3> order{ "tagging", "geotagging",
                                            "export" };
    check (!std::ranges::search (names, order).empty ());
    auto *panel = reveal ();
    check (button (panel, "apply GPX track file..."));
    auto *year = gtk_label_get_mnemonic_widget (
        GTK_LABEL (_label (panel, "date/time")));
    auto *hour = gtk_widget_get_first_child (
        gtk_widget_get_next_sibling (gtk_widget_get_parent (year)));
    auto *seconds = hour;
    for (int i = 0; i < 4; ++i)
      seconds = gtk_widget_get_next_sibling (seconds);
    auto text = [] (GtkWidget *w)
      { return std::string (gtk_editable_get_text (GTK_EDITABLE (w))); };
    check (text (year) == "2020" && text (hour) == "10"
           && text (seconds) == "03");
    auto edit
        = [&] (GtkWidget *entry, std::string value, const char *key = "Return")
      {
        check (gtk_widget_grab_focus (entry));
        send ("windowfocus --sync key ctrl+a type --delay 25 " + value);
        wait ([&] { return text (entry) == value; });
        send (std::string ("key ") + key);
        run_for (.08);
      };
    browse.clear_selection ();
    d.panels ().update ();
    check (!gtk_widget_is_sensitive (button (panel, "apply date/time")));
    check (
        !gtk_widget_is_sensitive (button (panel, "apply GPX track file...")));
    select (ids[0]);
    check (gtk_widget_is_sensitive (button (panel, "apply date/time")));
    edit (seconds, "09", "Escape");
    check (text (seconds) == "03" && photos () == original);
    edit (seconds, "05");
    auto *lock = GTK_TOGGLE_BUTTON (_tip (
        panel,
        "lock date/time offset value to apply it onto another selection"));
    gtk_toggle_button_set_active (lock, true);
    select (ids[1]);
    check (text (seconds) == "25"
           && !gtk_widget_is_sensitive (button (panel, "apply date/time")));
    click (panel, "apply offset");
    check (photos ().at (ids[1]).capture_time == "2020-08-09T10:00:25");
    gtk_toggle_button_set_active (lock, false);
    check (d.run ("catalog/undo") && photos () == original);
    check (d.run ("select/all"));
    d.panels ().update ();
    edit (seconds, "12");
    click (panel, "apply date/time");
    for (auto id : ids)
      check (geo::parse_time (photos ().at (id).capture_time, "UTC")
             == geo::parse_time ("2020-08-09T10:00:12Z"));
    check (d.run ("catalog/undo") && photos () == original);
    select (ids[0]);
    auto *zone = gtk_label_get_mnemonic_widget (
        GTK_LABEL (_label (panel, "camera time zone")));
    edit (zone, "Europe/Berlin");
    check (d.settings ().text ("plugins/lighttable/geotagging", "tz")
           == "Europe/Berlin");
    click (panel, "apply GPX track file...");
    _choose (gpx);
    auto *dialog = GTK_WIDGET (window ("GPX file track segments"));
    check (_label (dialog, "1 / 1") && _label (dialog, "walk")
           && photos () == original);
    click (dialog, "cancel");
    click (panel, "apply GPX track file...");
    _choose (gpx);
    select (ids[1]);
    click (GTK_WIDGET (window ("GPX file track segments")), "open");
    const auto tagged = photos ();
    check (std::abs (tagged.at (ids[0]).gps.value ().longitude - 3.6) < 1e-8
           && !tagged.at (ids[1]).gps);
    check (d.run ("catalog/undo") && photos () == original
           && d.run ("catalog/redo") && photos () == tagged);
    {
      auto reader = catalog_store::read_only (paths.database);
      check (geo::read_photos (reader) == tagged);
    }
    check (d.run ("select/all"));
    check (d.show ("map"));
    panel = reveal ();
    check (!button (panel, "apply GPX track file...")
           && text (zone) == "Europe/Berlin");
    edit (seconds, "05");
    g_signal_emit_by_name (_tip (panel, "select a GPX track file..."),
                           "clicked");
    _choose (gpx);
    click (GTK_WIDGET (window ("GPX file track segments")), "open");
    check (_label (panel, "0/2"));
    auto *preview = GTK_CHECK_BUTTON (
        gtk_widget_get_parent (_label (panel, "preview images")));
    check (gtk_check_button_get_active (preview));
    auto *all = GTK_CHECK_BUTTON (_tip (panel, "select all track segments"));
    gtk_check_button_set_active (all, true);
    check (_label (panel, "2/2"));
    auto *row = gtk_widget_get_parent (_label (panel, "2020:08:09 10:00:20"));
    gtk_check_button_set_active (
        GTK_CHECK_BUTTON (gtk_widget_get_first_child (row)), false);
    check (_label (panel, "1/2") && photos () == tagged);
    gtk_toggle_button_set_active (lock, true);
    click (panel, "select images");
    check (browse.selection () == std::set{ ids[0] } && _label (panel, "1/1"));
    gtk_toggle_button_set_active (lock, false);
    click (panel, "apply offset and geo-location");
    check (!gtk_check_button_get_active (preview));
    final = photos ();
    check (std::abs (final.at (ids[0]).gps.value ().longitude - 4) < 1e-8
           && final.at (ids[0]).capture_time == "2020-08-09T10:00:05"
           && final.at (ids[1]) == original.at (ids[1]));
    check (d.run ("catalog/undo")
           && photos ().at (ids[0]).gps == tagged.at (ids[0]).gps
           && photos ().at (ids[0]).capture_time
                  == final.at (ids[0]).capture_time);
    check (d.run ("catalog/undo") && photos () == tagged);
    check (d.run ("catalog/redo") && d.run ("catalog/redo")
           && photos () == final);
    check (d.show ("lighttable"));
    panel = reveal ();
    check (text (seconds) == "05"
           && button (panel, "apply GPX track file..."));
  }
  catalog_store reopened (paths.database);
  check (geo::read_photos (reopened) == final);
}
