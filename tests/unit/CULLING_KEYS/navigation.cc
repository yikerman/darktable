/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/profile.h"
#include "ui/libs/file_jobs.hpp"

#include <algorithm>
#include <format>

using namespace dt;
using namespace dt::cases;

static void
_point (desk &d, version_id id, const char *gesture)
{
  auto *photo = GTK_WIDGET (d.table ()->picture (id));
  check (photo);
  gtk_test_widget_wait_for_draw (photo);
  graphene_rect_t box;
  check (gtk_widget_compute_bounds (photo, GTK_WIDGET (d.window ()), &box));
  const auto scale = gtk_widget_get_scale_factor (photo);
  send (std::format ("mousemove --window %1 {} {} {}",
                     int ((box.origin.x + box.size.width / 2) * scale),
                     int ((box.origin.y + box.size.height / 2) * scale),
                     gesture));
  run_for (.08);
}

int
main ()
{
  cases::profile paths;
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.culling", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  std::vector<version_id> ids;
  {
    desktop d (app, paths.database);
    std::vector<std::filesystem::path> files;
    for (int i = 1; i <= 5; ++i)
      {
        files.push_back (paths.home / std::format ("{}.tif", i));
        write_chart (files.back (), i);
      }
    import_files (d, files);
    auto &browse = d.browse ();
    auto &table = *d.table ();
    wait ([&] { return browse.size () == files.size () && !d.busy (); });
    for (const auto &row : table.rows ())
      ids.push_back (row.id);
    const auto a = ids[0], b = ids[1], c = ids[2], fourth = ids[3],
               last = ids[4];
    const auto cell = [&] (version_id id)
      { return browse_cell{ browse.generation (), id }; };
    const auto gesture
        = [&] (const char *input, board_layout mode,
               std::initializer_list<version_id> expected,
               std::source_location site = std::source_location::current ())
      {
        send (input);
        run_for (.06);
        wait ([&] { return !d.busy (); }, 5, site);
        check (table.view ().layout == mode
                   && std::ranges::equal (table.rows (), expected, {},
                                          &browse_row::id),
               site);
        if (mode >= board_layout::fixed && expected.size ())
          check (table.view ().first == *expected.begin (), site);
      };
    using enum board_layout;
    send ("windowfocus --sync");
    _point (d, a, "click 1 mousemove 20 20");
    gesture ("key x", fixed, { a, b });
    gesture ("key Right", fixed, { b, c });
    check (browse.anchor () == b);
    check (d.targets ().versions == std::vector{ b });
    gesture ("key Escape 3", grid, { a, b, c, fourth, last });
    check (browse.selection () == std::set{ b, c });
    for (const auto id : ids)
      check (read_facts (d.store (), id).rating
             == (id == b || id == c ? 3 : 1));

    gesture ("key x", fixed, { b, c });
    gesture ("key End", fixed, { fourth, last });
    gesture ("key Down", fixed, { fourth, last });
    gesture ("key Up", fixed, { c, fourth });
    gesture ("key Prior", fixed, { a, b });
    gesture ("key Left", fixed, { a, b });
    gesture ("key shift+Next", fixed, { c, fourth });
    gesture ("key Next", fixed, { fourth, last });
    gesture ("key Home", fixed, { a, b });

    _point (d, b, "");
    gesture ("key Right", fixed, { b, c });
    check (d.targets ().versions == std::vector{ c });
    gesture ("key Left", fixed, { a, b });
    check (d.targets ().versions == std::vector{ b });
    send ("mousemove 20 20");
    auto *spin = d.panels ().widget ("thumbnail_size");
    check (gtk_widget_grab_focus (spin));
    gesture ("key Right", fixed, { a, b });
    check (gtk_widget_is_ancestor (gtk_window_get_focus (d.window ()), spin));
    _point (d, b, "click 1 mousemove 20 20");
    gesture ("key Right", fixed, { b, c });
    check (browse.select (cell (last)));
    gesture ("key Left", fixed, { c, fourth });
    check (browse.selection () == std::set{ last });
    gesture ("key Escape", grid, { a, b, c, fourth, last });

    check (browse.select (cell (a))
           && browse.select (cell (c), selection_mode::toggle));
    gesture ("key x", fixed, { a, c });
    gesture ("key Right", fixed, { a, c });
    gesture ("key ctrl+r", fixed, { a, c });
    check (!table.view ().restricted);
    gesture ("key Right", fixed, { b, c });
    gesture ("key ctrl+r Right", fixed, { b, c });
    gesture ("key Left", fixed, { a, c });
    gesture ("key Escape shift+x", fixed, { a, b });
    gesture ("key Escape f", preview, { a });
    gesture ("key Right", preview, { c });
    gesture ("key Escape shift+f Right", preview, { b });
    gesture ("key Escape ctrl+x", dynamic, { a, c });
    gesture ("key ctrl+r Right", dynamic, { a, c });
    check (table.view ().restricted
           && browse.selection () == std::set{ a, c });
    gesture ("key x", grid, { a, b, c, fourth, last });
    gesture ("key x ctrl+x", grid, { a, b, c, fourth, last });
    gesture ("key x less", dynamic, { a, c });
    check (d.run ("layout/fixed") && table.view ().layout == fixed);
    check (d.run ("layout/dynamic") && table.view ().layout == dynamic);
    gesture ("keydown w key Right", preview, { c });
    gesture ("keyup w", dynamic, { a, c });
    check (browse.select (cell (last), selection_mode::toggle));
    gesture ("key Escape x", fixed, { a, c });
    gesture ("key Right", fixed, { c, last });
    gesture ("key End", fixed, { c, last });
    gesture ("key Left", fixed, { a, c });
    check (browse.selection () == std::set{ a, c, last });
    const auto all = browse.filter ();
    d.filter ({ .minimum_rating = 3 });
    gesture ("key Right", fixed, { c });
    check (browse.selection () == std::set{ c });
    d.filter ({ .minimum_rating = 5 });
    gesture ("key Right End", fixed, {});
    check (!browse.anchor () && browse.selection ().empty ());
    gesture ("key Escape f", grid, {});
    d.filter (all);
    gesture ("key ctrl+x", dynamic, {});
    browse.clear_selection ();
    gesture ("key Right", dynamic, {});
    gesture ("key Escape ctrl+x", dynamic, {});
    check (d.targets ().versions.empty ());
    gesture ("key Escape", grid, { a, b, c, fourth, last });
    _point (d, a, "click 1 mousemove 20 20");
    gesture ("keydown w key Right", preview, { b });
    gesture ("keyup w", grid, { a, b, c, fourth, last });
    check (browse.selection () == std::set{ b });
    gesture ("key x", fixed, { b, c });
    gesture ("keydown w key Right", preview, { c });
    gesture ("keyup w", fixed, { b, c });
    check (browse.anchor () == c);
    gesture ("key Escape", grid, { a, b, c, fourth, last });
    check (browse.select (cell (a)));
    gesture ("key --delay 0 x Right Escape 4", grid,
             { a, b, c, fourth, last });
    for (const auto id : ids)
      check (read_facts (d.store (), id).rating
             == (id == b || id == c ? 4 : 1));
    check (browse.select (cell (last), selection_mode::extend));
    check (browse.selection () == std::set{ c, fourth, last });
    check (browse.select (cell (b), selection_mode::extend));
    check (browse.selection () == std::set{ b, c });
    d.close ();
  }
  {
    desktop d (app, paths.database);
    auto &browse = d.browse ();
    check (browse.selection () == std::set{ ids[1], ids[2] });
    const auto page = browse.page (0, 5);
    check (browse.select (page.cell (0))
           && browse.select (page.cell (2), selection_mode::toggle));
    check (d.run ("culling"));
    d.close ();
  }
  desktop reopened (app, paths.database);
  wait ([&] { return !reopened.busy (); });
  auto &table = *reopened.table ();
  check (reopened.browse ().selection () == std::set{ ids[0], ids[2] });
  check (table.view ().layout == board_layout::fixed
         && table.view ().restricted);
  check (std::ranges::equal (table.rows (), std::array{ ids[0], ids[2] }, {},
                             &browse_row::id));
  check (reopened.run ("preview") && table.step (1)
         && table.rows ().front ().id == ids[2]);
  check (reopened.open (ids[2]));
  auto editing = [&] (version_id id)
    {
      wait ([&]
              { return reopened.editor ()->current () && !reopened.busy (); });
      check (reopened.editor ()->current ()->document.version ().id == id);
    };
  const auto back = [&] (board_layout expected)
    {
      check (reopened.show ("lighttable"));
      wait (
          [&]
            { return reopened.view () == "lighttable" && !reopened.busy (); });
      check (reopened.table ()->view ().layout == expected);
    };
  editing (ids[2]);
  check (reopened.run ("next"));
  editing (ids[3]);
  back (board_layout::preview);
  check (reopened.table ()->view ().first == ids[2]
         && reopened.browse ().selection () == std::set{ ids[0], ids[2] });
  check (reopened.run ("layout/exit")
         && reopened.table ()->view ().first == ids[0]);
  check (reopened.shortcut (GDK_KEY_w, {}) && reopened.table ()->step (1));
  check (reopened.open (ids[2]));
  editing (ids[2]);
  back (board_layout::fixed);

  check (reopened.run ("layout/exit"));
  auto &browse = reopened.browse ();
  check (browse.select ({ browse.generation (), ids[0] }));
  check (reopened.run ("preview") && reopened.open (ids[0]));
  editing (ids[0]);
  check (reopened.run ("next"));
  editing (ids[1]);
  back (board_layout::preview);
  check (reopened.table ()->view ().first == ids[0]
         && browse.selection () == std::set{ ids[0] });
  check (reopened.open (ids[0]));
  editing (ids[0]);
  reopened.filter ({ .minimum_rating = 4 });
  back (board_layout::grid);
  check (!browse.position (ids[0]) && browse.selection ().empty ());
}
