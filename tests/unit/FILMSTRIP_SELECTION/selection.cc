/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/profile.h"
#include "ui/libs/file_jobs.hpp"
#include <format>

using namespace dt;
using namespace dt::cases;

static void
_press (desk &d, version_id id, const std::string &gesture = "click 1")
{
  auto *picture = GTK_WIDGET (d.table ()->picture (id));
  check (picture);
  gtk_test_widget_wait_for_draw (picture);
  graphene_rect_t bounds;
  check (
      gtk_widget_compute_bounds (picture, GTK_WIDGET (d.window ()), &bounds));
  auto scale = gtk_widget_get_scale_factor (picture);
  send (std::format ("windowfocus --sync mousemove --window %1 {} {} {}",
                     int ((bounds.origin.x + bounds.size.width / 2) * scale),
                     int ((bounds.origin.y + bounds.size.height / 2) * scale),
                     gesture));
  if (gesture != "mousedown 1")
    send ("mousemove 1260 950");
  run_for (.05);
}

static void
_atomic (catalog_store &store)
{
  browse_session browse;
  browse.refresh (store);
  const auto page = browse.page (0, 4);
  const auto a = page.cell (0), b = page.cell (1), c = page.cell (2);
  constexpr auto editing = browse_mode::editing;
  int changes = 0;
  std::optional<version_id> anchor;
  std::set<version_id> selection;
  browse.observe (
      [&]
        {
          ++changes;
          anchor = browse.anchor ();
          selection = browse.selection ();
        });
  check (browse.select (b) && changes == 1 && anchor == b.id
         && selection == std::set{ b.id });
  check (browse.select (a, selection_mode::replace, editing) && changes == 2
         && anchor == b.id && selection == std::set{ a.id, b.id });
  check (browse.activate (c) && changes == 3 && anchor == c.id
         && selection == std::set{ a.id, c.id });
  browse.refresh (store);
  check (!browse.select (a, selection_mode::replace, editing)
         && !browse.activate (a) && changes == 4);
  check (browse.anchor () == c.id
         && browse.selection () == std::set{ a.id, c.id });
}

static void
_edit (desk &d, version_id target, version_id other)
{
  auto db = catalog_store::read_only (d.store ().file ());
  const auto previous = find_version (db, other)->head;
  const auto image = d.editor ()->current ();
  const auto before = image->document.editor.current ();
  check (d.run ("add_exposure"));
  const auto edited = image->document.editor.current ();
  check (edited != before && d.run ("undo")
         && image->document.editor.current () == before);
  check (d.run ("redo") && d.editor ()->save ());
  wait ([&] { return !d.busy (); });
  check (find_version (db, other)->head == previous);
  const auto saved = find_version (db, target)->head;
  check (saved && *load_revision (db, *saved).root == *edited);
}

int
main ()
{
  cases::profile paths;
  g_set_application_name ("darktable");
  auto *app = gtk_application_new ("org.darktable.test.filmstrip",
                                   G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  {
    cases::desktop d (app, paths.database);
    std::vector<std::filesystem::path> files;
    for (int i = 1; i <= 4; ++i)
      {
        files.push_back (paths.home / std::format ("{}.tif", i));
        write_chart (files.back (), i);
      }
    import_files (d, files);
    wait ([&] { return !d.busy (); });
    _atomic (d.store ());
    auto &browse = d.browse ();
    const auto page = browse.page (0, 4);
    const auto a = page.cell (0).id, b = page.cell (1).id,
               c = page.cell (2).id, last = page.cell (3).id;
    _press (d, b);
    check (!d.editor () && browse.anchor () == b
           && browse.selection () == std::set{ b });
    check (d.open (b));
    wait ([&] { return !d.busy () && d.editor ()->current (); });
    const auto expect
        = [&] (version_id active, std::set<version_id> selected,
               std::source_location site = std::source_location::current ())
      {
        wait (
            [&]
              {
                return !d.busy () && browse.anchor () == active
                       && browse.selection () == selected;
              },
            5, site);
        check (d.editor ()->current ()->document.version ().id == active
                   && d.targets ().versions == std::vector{ active },
               site);
      };
    _press (d, last);
    expect (b, { b, last });
    _edit (d, b, last);
    constexpr auto shift = "keydown Shift click 1 keyup Shift";
    constexpr auto ctrl = "keydown Ctrl click 1 keyup Ctrl";
    _press (d, a, shift);
    expect (b, { a, b, c, last });
    _press (d, c, shift);
    expect (b, { c, last });
    _press (d, b, ctrl);
    expect (b, { b, c, last });
    _press (d, last, ctrl);
    expect (b, { b, c });
    _press (d, a, ctrl);
    expect (b, { a, b, c });
    _press (d, c, "click --repeat 2 --delay 80 1");
    expect (c, { a, c });
    _edit (d, c, a);
    const auto navigate = [&] (const std::string &key)
      {
        auto *table = d.table ()->widget ();
        check (gtk_widget_grab_focus (
            gtk_scrolled_window_get_child (GTK_SCROLLED_WINDOW (table))));
        check (gtk_widget_is_ancestor (gtk_window_get_focus (d.window ()),
                                       table));
        send ("key " + key);
      };
    navigate ("BackSpace");
    expect (b, { a, c });
    navigate ("space");
    expect (c, { a, c });
    _press (d, c);
    expect (c, { c });
    send ("key space");
    expect (last, { last });
    send ("key space");
    expect (a, { a });
    send ("key BackSpace");
    expect (last, { last });

    _press (d, a, "mousedown 1");
    auto *strip = d.table ()->widget ();
    gtk_widget_set_sensitive (strip, false);
    gtk_widget_set_sensitive (strip, true);
    send ("mouseup 1 mousemove 1260 950");
    run_for (.5);
    expect (last, { last });
    _press (d, b, "mousedown 1");
    send ("mousemove 1260 950 mouseup 1");
    run_for (.5);
    expect (last, { last });
    _press (d, c, "mousedown 1");
    d.filter ({ .descending = true });
    send ("mouseup 1 mousemove 1260 950");
    run_for (.5);
    expect (last, { last });
    _press (d, b);
    d.filter ({});
    run_for (.5);
    expect (last, { last });
    _press (d, c);
    check (d.show ("lighttable"));
    run_for (.5);
    check (browse.anchor () == last
           && browse.selection () == std::set{ last });
    check (d.open (b));
    wait ([&] { return !d.busy (); });
    _press (d, a);
  }
  run_for (.5);
  g_object_unref (app);
}
