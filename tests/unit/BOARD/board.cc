/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/desktop/transfer.h"
#include "ui/libs/file_jobs.hpp"
#include "ui/views/preview.hpp"

#include <format>
#include <fstream>

using namespace dt;
using namespace dt::cases;

static void
_mouse (desk &d, version_id id, double x, double y, const std::string &buttons)
{
  auto *image = GTK_WIDGET (d.table ()->picture (id));
  check (image);
  auto *tile = gtk_widget_get_parent (image);
  gtk_test_widget_wait_for_draw (tile);
  graphene_rect_t bounds;
  check (gtk_widget_compute_bounds (tile, GTK_WIDGET (d.window ()), &bounds));
  const int scale = gtk_widget_get_scale_factor (tile);
  send (std::format ("mousemove --window %1 {} {} {}",
                     int ((bounds.origin.x + x * bounds.size.width) * scale),
                     int ((bounds.origin.y + y * bounds.size.height) * scale),
                     buttons));
  run_for (.08);
}

static void
_strip (desk &d, int offset, const std::string &gesture)
{
  auto *strip = d.panels ().widget ("filmstrip");
  gtk_test_widget_wait_for_draw (strip);
  graphene_rect_t r;
  check (gtk_widget_compute_bounds (strip, GTK_WIDGET (d.window ()), &r));
  const int scale = gtk_widget_get_scale_factor (strip);
  send (std::format (
      "mousemove --window %1 {} {} {}",
      int ((r.origin.x + r.size.width / 2 + offset * r.size.height) * scale),
      int ((r.origin.y + r.size.height / 2) * scale), gesture));
  run_for (.15);
}

static void
_targets (desk &d)
{
  d.filter ({});
  auto &b = d.browse ();
  auto &table = *d.table ();
  const auto settled = [&] { return !d.busy (); };
  const auto select
      = [&] (version_id id, selection_mode mode = selection_mode::replace)
    { check (b.select ({ b.generation (), id }, mode)); };
  const auto facts
      = [&] (version_id id) { return read_facts (d.store (), id); };
  const auto page = b.page (0, 4);
  const auto a = page.cell (0).id, second = page.cell (1).id,
             c = page.cell (2).id, last = page.cell (3).id;
  const std::array ids{ a, second, c, last };
  change_facts (
      d.store (), d.events (), ids,
      { .rating = 0, .rejected = false, .labels = { { 0, false } } });
  d.settings ().set (prefer_hover, false);
  select (a);
  wait (settled);
  _mouse (d, second, .5, .95, "click 1");
  check (facts (a).rating == 0 && facts (second).rating == 3
         && b.selection () == std::set{ second });
  _mouse (d, second, .05, .95, "click 1");
  check (facts (second).rejected && !facts (a).rejected);
  _mouse (d, second, .05, .95, "click 1");
  check (!facts (second).rejected);
  select (a);
  _mouse (d, second, .95, .95, "click 1");
  send ("key Home Return");
  wait ([&] { return facts (second).labels.contains (0); });
  check (!facts (a).labels.contains (0));
  graphene_rect_t r;
  check (gtk_widget_compute_bounds (table.widget (), GTK_WIDGET (d.window ()),
                                    &r));
  const auto scale = gtk_widget_get_scale_factor (table.widget ());
  send (std::format ("mousemove --window %1 {} {} click 1",
                     int ((r.origin.x + r.size.width / 2) * scale),
                     int ((r.origin.y + r.size.height * .8) * scale)));
  wait ([&] { return b.selection ().empty (); });

  select (a);
  select (last, selection_mode::extend);
  const auto all = b.selection ();
  check (d.run ("culling/dynamic"));
  wait (settled);
  check (d.targets ().versions.empty ());
  _mouse (d, c, .30, .42, "click 1");
  check (d.targets ().versions == std::vector{ c } && b.selection () == all);
  send ("key 3 F1");
  wait ([&]
          { return facts (c).rating == 3 && facts (c).labels.contains (0); });
  check (!facts (last).rating && !facts (last).labels.contains (0));
  run_for (.4);
  _mouse (d, c, .30, .42, "click 1");
  check (d.targets ().versions.empty () && b.selection () == all);
  check (d.run ("layout/exit"));
  send ("keydown w");
  wait (
      [&]
        {
          return table.view ().layout == board_layout::preview && !d.busy ();
        });
  const auto preview = table.rows ().front ().id;
  check (d.targets ().versions == std::vector{ preview });
  send ("key 2 keyup w");
  wait ([&] { return !table.culling (); });
  check (facts (preview).rating == 2 && !facts (last).rating);
  const auto custom_bindings = d.actions ().changes ();
  const shortcut remapped{
    { inputs::kind::key, GDK_KEY_F8, 0, GDK_CONTROL_MASK }, { "preview/focus" }
  };
  d.actions ().replace (d.actions ().assign (remapped), true);
  send ("keydown Control_L keydown F8");
  wait ([&] { return table.view ().detect && !d.busy (); });
  send ("keyup Control_L key a");
  run_for (.1);
  check (table.view ().detect);
  send ("keyup F8");
  wait ([&] { return !table.culling (); });
  d.actions ().replace (custom_bindings, true);
  check (d.run ("culling/dynamic"));
  wait (settled);
  _strip (d, 2, "keydown Ctrl click 1 keyup Ctrl");
  check (!d.editor () && b.selection () == std::set{ a, second, last });
  _strip (d, 1, "keydown Shift click 1 keyup Shift");
  check (!d.editor () && b.selection () == std::set{ second, c, last });
  _strip (d, 1, "click 1");
  check (!d.editor () && b.selection () == std::set{ c }
         && table.rows ().front ().id == c);
  check (d.run ("layout/exit"));

  const auto copy = duplicate_version (d.store (), d.events (), second);
  change_facts (d.store (), d.events (), std::array{ copy, second },
                { .rating = 1 });
  d.filter ({ .group_sources = true });
  d.settings ().set (prefer_hover, true);
  select (a);
  select (second, selection_mode::toggle);
  wait (settled);
  const auto old = browse_cell{ b.generation (), second };
  check (b.target (old).versions == std::vector{ second, copy });
  _mouse (d, second, .5, .95, "click 1");
  check (b.target (old).versions.empty () && facts (a).rating == 2
         && facts (copy).rating == 3);
  select (a);
  select (second, selection_mode::toggle);
  _mouse (d, second, .05, .95, "click 1");
  check (facts (second).rejected && facts (copy).rejected
         && !facts (a).rejected);
  select (a);
  select (second, selection_mode::toggle);
  _mouse (d, second, .95, .95, "click 1");
  send ("key Home Return");
  wait (
      [&]
        {
          return !facts (copy).labels.contains (0)
                 && !facts (second).labels.contains (0);
        });
  check (!facts (a).labels.contains (0));
  select (a);
  select (second, selection_mode::toggle);
  send ("mousemove 1230 950");
  check (d.run ("culling/dynamic"));
  wait (settled);
  b.hover ({});
  check (d.targets ().versions == std::vector{ a, second, copy });
  check (d.shortcut (GDK_KEY_4, {}) && d.shortcut (GDK_KEY_F2, {}));
  for (const auto id : { a, second, copy })
    check (facts (id).rating == 4 && facts (id).labels.contains (1));
  check (facts (last).rating == 0 && !facts (last).labels.contains (1));
  check (d.run ("layout/exit"));
  check (b.expand ({ b.generation (), second }, true));
  check (b.target ({ b.generation (), second }).versions
         == std::vector{ second });

  for (int i = 0; i < 12; ++i)
    duplicate_version (d.store (), d.events (), last);
  d.filter ({});
  d.settings ().set (center_strip, false);
  check (d.open (a));
  wait ([&] { return d.editor ()->current () && !d.busy (); });
  auto *strip = d.panels ().widget ("filmstrip");
  const auto height = gtk_widget_get_height (strip);
  for (const char *gesture : { "click 5", "keydown Shift click 5 keyup Shift",
                               "keydown Ctrl click 4 keyup Ctrl" })
    {
      _strip (d, 0, gesture);
      check (b.anchor () == a
             && d.editor ()->current ()->document.version ().id == a);
    }
  wait ([&] { return gtk_widget_get_height (strip) > height; });
  const auto end = b.page (b.size () - 1, 1).cell (0).id;
  check (d.open (end));
  wait ([&] { return !d.busy () && d.table ()->picture (end); });
  auto *image = GTK_WIDGET (d.table ()->picture (end));
  gtk_test_widget_wait_for_draw (image);
  check (gtk_widget_compute_bounds (image, strip, &r));
  check (r.origin.x >= 0
         && r.origin.x + r.size.width <= gtk_widget_get_width (strip));
}

int
main ()
{
  const auto mixed
      = pack_comparison (std::array{ 1.5, 2. / 3, 1.5, 2. / 3 }, 840, 684);
  check (mixed[0].height == 342 && mixed[1].height == 342
         && mixed[0].width == 513 && mixed[1].width == 228);
  check (mixed[1].x == mixed[0].x + mixed[0].width && mixed[2].y == 342
         && mixed[3].x == mixed[1].x);
  const auto portrait = pack_comparison (std::array{ 2. / 3 }, 1440, 960);
  check (portrait.front ().x == 400 && portrait.front ().width == 640
         && portrait.front ().height == 960);
  cases::profile paths;
  g_log_set_writer_func (cases::popup_log, nullptr, nullptr);
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.board", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  cases::desktop d (app, paths.database);
  std::vector<std::filesystem::path> files;
  for (int i = 1; i <= 4; ++i)
    {
      files.push_back (paths.home / std::format ("{}.tif", i));
      write_chart (files.back (), i);
    }
  const auto upper = paths.home / "1.WAV", lower = paths.home / "1.wav";
  std::ofstream (upper) << "upper";
  check (voice_note (files[0]) == upper);
  std::ofstream (lower) << "lower";
  check (voice_note (files[0]) == lower && voice_note (files[1]).empty ());
  d.settings ().override ("ui_last/import_initial_rating=0");
  import_files (d, files);
  wait ([&] { return !d.busy (); });
  auto &b = d.browse ();
  const auto page = b.page (0, 4);
  const auto a = page.cell (0).id, second = page.cell (1).id,
             c = page.cell (2).id, last = page.cell (3).id;
  const auto facts
      = [&] (version_id id) { return read_facts (d.store (), id); };
  const auto select
      = [&] (version_id id, selection_mode mode = selection_mode::replace)
    { check (b.select ({ b.generation (), id }, mode)); };
  auto &t = *d.table ();
  check (t.view ().size == 5 && !t.culling ());
  auto *marks = d.panels ().widget ("ratings");
  auto *size = d.panels ().widget ("thumbnail_size");
  auto *strip = d.panels ().widget ("filmstrip");
  check (marks && size && strip && !gtk_widget_get_visible (strip));
  graphene_rect_t m, s;
  check (gtk_widget_compute_bounds (marks, GTK_WIDGET (d.window ()), &m)
         && gtk_widget_compute_bounds (size, GTK_WIDGET (d.window ()), &s));
  check (m.origin.x < s.origin.x && std::abs (m.origin.y - s.origin.y) < 10);
  select (a);
  send ("windowfocus --sync");
  _mouse (d, second, .5, .5, "key 3");
  check (facts (second).rating == 3 && facts (a).rating != 3);
  d.settings ().set (prefer_hover, false);
  _mouse (d, second, .5, .5, "key F1");
  check (facts (a).labels == std::set{ 0 } && facts (second).labels.empty ());
  b.clear_selection ();
  b.hover ({ { b.generation (), second } });
  check (d.targets ().versions.empty ());
  select (a);
  select (second, selection_mode::toggle);
  d.run ("rate/1");
  check (facts (a).rating == 1 && facts (second).rating == 1);
  d.run ("rate/1");
  check (!facts (a).rating && !facts (second).rating);
  d.run ("rate/4");
  d.run ("rate/reject");
  check (facts (a).rejected && facts (second).rejected);
  d.run ("rate/reject");
  check (facts (a).rating == 4 && !facts (second).rejected);
  d.run ("label/0");
  check (facts (a).labels == std::set{ 0 }
         && facts (second).labels == std::set{ 0 });
  d.run ("label/0");
  check (facts (a).labels.empty () && facts (second).labels.empty ());
  d.settings ().set (prefer_hover, true);
  _mouse (d, second, .5, .95, "click 1");
  check (facts (second).rating == 3 && facts (a).rating == 4);
  _mouse (d, second, .95, .95, "click 1");
  send ("key Home Return");
  wait ([&] { return facts (second).labels == std::set{ 0 }; });
  select (a);
  send ("mousemove 1230 950 key x");
  wait ([&] { return !d.busy () && t.rows ().size () == 2; });
  check (b.selection () == std::set{ a, second });
  check (d.run ("layout/exit"));
  select (a);
  select (last, selection_mode::extend);
  send ("mousemove 1230 950 key ctrl+x");
  wait ([&] { return t.culling () == 4 && !d.busy (); });
  check (gtk_widget_get_visible (strip) && t.rows ().front ().id == a
         && t.rows ().back ().id == last);
  _mouse (d, c, .65, .6, "");
  check (b.hovering () == c && d.run ("rate/2"));
  check (b.hovering () == c && d.run ("label/1"));
  check (facts (c).labels.contains (1) && !facts (last).labels.contains (1));
  check (d.run ("label/1"));
  check (facts (c).rating == 2 && facts (second).rating == 3
         && facts (last).rating != 2);
  check (d.run ("layout/exit") && !t.culling ());
  select (a);
  send ("mousemove 1230 950");
  run_for (.1);
  std::promise<void> release;
  auto gate = release.get_future ().share ();
  std::atomic<bool> started = false, canceled = false;
  const int preview_edge
      = gtk_widget_get_width (GTK_WIDGET (d.window ())) * .8;
  t.set_loader (
      [&, gate, load = d.thumbnails ()] (const browse_page &row, int edge,
                                         std::stop_token stop)
        {
          if (edge > preview_edge)
            {
              started = true;
              gate.wait ();
              canceled = stop.stop_requested ();
            }
          return load (row, edge, stop);
        });
  send ("keydown w");
  wait ([&] { return started.load (); });
  check (t.culling () == 1 && d.alone_shown () && t.busy ());
  send ("keyup w");
  wait ([&] { return !t.culling () && !d.alone_shown (); });
  release.set_value ();
  wait ([&] { return canceled.load () && !d.busy (); });
  check (t.rows ().size () == 4 && t.picture (a)
         && gtk_picture_get_paintable (t.picture (a)));
  t.set_loader (d.thumbnails ());
  check (d.run ("preview") && t.rows ().front ().id == a);
  send ("key 5 F5");
  wait (
      [&]
        {
          return facts (a).rating == 5 && facts (a).labels == std::set{ 4 };
        });
  check (d.run ("layout/exit"));
  d.filter ({ .sort = browse_sort::custom });
  check (copy_transfer (
      t.widget (),
      version_transfer{ { b.generation () }, { c }, { files[2] } }));
  auto *formats
      = gdk_clipboard_get_formats (gtk_widget_get_clipboard (t.widget ()));
  check (gdk_content_formats_contain_gtype (formats, GDK_TYPE_FILE_LIST));
  check (paste_transfer (
      gtk_widget_get_parent (gtk_widget_get_parent (t.widget ()))));
  wait ([&] { return b.position (c) == 3; });
  wait ([&] { return !d.busy (); });
  gtk_test_widget_wait_for_draw (t.widget ());
  wait ([&] { return !d.busy (); });
  send ("windowfocus --sync");
  _mouse (d, c, .5, .5, "mousedown 1");
  _mouse (d, c, .25, .5, "");
  run_for (.18);
  _mouse (d, last, .5, .5, "");
  _mouse (d, second, .55, .5, "");
  _mouse (d, second, .25, .5, "");
  _mouse (d, second, .2, .5, "");
  run_for (.11);
  send ("mouseup 1");
  wait ([&] { return b.position (c) == 1; });
  check (d.run ("layout/zoomable"));
  check (t.view ().layout == board_layout::zoomable);
  check (d.run ("layout/zoom_in") && t.view ().size == 4);
  check (d.run ("layout/grid") && t.view ().size == 4);
  check (d.run ("layout/zoom_out") && t.view ().size == 5);
  check (d.open (a));
  wait ([&] { return d.editor ()->current () && !d.busy (); });
  send ("mousemove 520 350 key 3 F4");
  wait (
      [&]
        {
          return facts (a).rating == 3 && facts (a).labels == std::set{ 3, 4 };
        });
  check (d.show ("lighttable"));
  wait ([&] { return !d.busy (); });
  const auto row = b.page (*b.position (a), 1).rows.front ();
  check (row.labels == std::set{ 3, 4 } && row.rating == 3);
  _targets (d);
  thumbnail_overlay overlay;
  overlay.options.mode = overlay_mode::block;
  overlay.visible = true;
  overlay.row.group_size = 2;
  check (overlay.hit (900, 500, 700, 10).empty ()
         && overlay.hit (900, 500, 240, 10) == "group");
}
