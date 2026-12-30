/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/catalog_schema/sql.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/desktop/transfer.h"
#include "ui/libs/collect.hpp"
#include "ui/libs/file_jobs.hpp"

#include <fstream>
#include <source_location>

using namespace dt;
using namespace dt::cases;

namespace
{
void
_leave (desk &d, std::source_location site = std::source_location::current ())
{
  bool left = false;
  d.leave ([&] { left = true; });
  wait ([&] { return left; }, 14, site);
}

void
_slides (desk &d, const char *file)
{
  check (d.shortcut (GDK_KEY_s, {}));
  wait (
      [&]
        {
          return d.view () == "slideshow" && !d.busy ()
                 && find (
                     GTK_WIDGET (d.window ()),
                     [file] (GtkWidget *w)
                       {
                         return GTK_IS_PICTURE (w) && gtk_widget_get_mapped (w)
                                && gtk_picture_get_paintable (GTK_PICTURE (w))
                                && !g_strcmp0 (
                                    gtk_picture_get_alternative_text (
                                        GTK_PICTURE (w)),
                                    file);
                       });
        });
  check (d.run ("slideshow/exit"));
  wait ([&] { return d.view () == "lighttable" && !d.busy (); });
}

void
_sql (catalog_store &store, const char *sql)
{
  catalog_write tx (store);
  statement (tx, sql).run ();
  tx.commit ();
}

GtkWidget *
_question ()
{
  auto *windows = gtk_window_get_toplevels ();
  for (guint i = 0; i < g_list_model_get_n_items (windows); ++i)
    {
      g_autoptr (GtkWidget) w
          = GTK_WIDGET (g_list_model_get_item (windows, i));
      if (button (w, "leave without saving"))
        return w;
    }
  return nullptr;
}

std::filesystem::path
_photo (const std::filesystem::path &folder, char name)
{
  const auto file = folder / (std::string (1, name) + ".ppm");
  std::ofstream (file, std::ios::binary) << "P6\n16 16\n255\n"
                                         << std::string (16 * 16 * 3, name);
  return file;
}

void
_filter (desk &d, const browse_query &query)
{
  collections::session (d)->apply (query);
  wait ([&] { return d.browse ().filter () == query; });
}

desk
_launch (GtkApplication *app, const profile &paths, settings_store &settings,
         std::optional<desk::opening> request)
{
  return desk (app, { .catalog = paths.database,
                      .settings = settings,
                      .parts = desktop_parts (),
                      .initial = std::move (request) });
}

void
_offline (GtkApplication *app, const profile &paths, const local_files &files)
{
  settings_store settings (paths.config / "failure.ini");
  settings.override ("ui/welcomed=1");
  settings.override ("backup/days=0");
  version_id b;
  browse_query filter;
  {
    auto d = _launch (app, paths, settings, desk::opening{ paths.output });
    import_files (d, { files[1] });
    wait ([&] { return !d.busy () && d.browse ().size () == 1; });
    const auto row = d.browse ().page (0, 1).cell (0);
    b = row.id;
    check (d.browse ().select (row));
    filter = d.browse ().filter ();
    filter.filters
        = { { parse_rule (collection_property::filename, "b.ppm") } };
    _filter (d, filter);
    _leave (d);
  }
  for (auto index : { 0, 2 })
    {
      auto d
          = _launch (app, paths, settings,
                     desk::opening{ paths.output, desk::opening::darkroom });
      const auto file = files[index];
      // the import succeeded but the original goes offline before opening
      auto gone = d.events ().subscribe (
          [&] (const edit_event &event)
            {
              if (std::holds_alternative<catalog_change> (event))
                std::filesystem::rename (file, file.string () + ".away");
            });
      import_files (d, { file }, true);
      wait (
          [&]
            {
              return d.editor ()
                     && d.editor ()->error ().contains ("is not available");
            });
      check (d.editor ()->error ().contains (file.filename ().string ()));
      check (d.targets ().versions.empty ());
      if (index == 0)
        check (d.show ("lighttable"));
      wait ([&] { return d.view () == "lighttable"; }, 14);
      check (d.browse ().edit_target () == b && d.browse ().filter () == filter
             && d.targets ().versions == std::vector{ b });
      _leave (d);
    }
}
}

int
main (int argc, char **)
{
  cases::profile paths;
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.selection-reopen", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));

  local_files files;
  for (char name : std::string_view ("abcd"))
    files.push_back (_photo (paths.output, name));

  if (argc > 1)
    {
      g_log_set_writer_func (cases::popup_log, nullptr, nullptr);
      _offline (app, paths, files);
      return 0;
    }

  version_id a, b, c, last;
  {
    desktop d (app, paths.database);
    import_files (d, files);
    auto &browse = d.browse ();
    wait ([&] { return !d.busy () && browse.size () == 4; });
    const auto page = browse.page (0, 4);
    a = page.cell (0).id;
    b = page.cell (1).id;
    c = page.cell (2).id;
    last = page.cell (3).id;
    auto other = catalog_store::existing (paths.database);
    catalog_write held (other);
    check (browse.select (page.cell (1)) && browse.focus (page.cell (0))
           && browse.hover (page.cell (2)));
    d.close ();
  }
  {
    desktop d (app, paths.database);
    auto &browse = d.browse ();
    check (browse.selection () == std::set{ b } && !browse.hovering ());
    check (d.targets ().versions == std::vector{ b });
    _slides (d, "b.ppm");
    check (d.run ("rate/3"));
    check (read_facts (d.store (), b).rating == 3);
    for (auto id : { a, c, last })
      check (read_facts (d.store (), id).rating == 1);
    check (browse.select ({ browse.generation (), last },
                          selection_mode::toggle));
    _leave (d);
  }
  {
    desktop d (app, paths.database);
    auto &browse = d.browse ();
    check (browse.selection () == std::set{ b, last });
    check (d.targets ().versions == std::vector{ b, last });
    _slides (d, "b.ppm");
    check (d.run ("rate/4"));
    for (auto id : { b, last })
      check (read_facts (d.store (), id).rating == 4);
    for (auto id : { a, c })
      check (read_facts (d.store (), id).rating == 1);
    check (
        browse.select ({ browse.generation (), a }, selection_mode::extend));
    check (d.targets ().versions == std::vector{ a, b, c, last });
    browse.clear_selection ();
    _leave (d);
  }
  {
    desktop d (app, paths.database);
    auto &browse = d.browse ();
    check (browse.selection ().empty () && d.targets ().versions.empty ());
    check (d.run ("rate/5") && read_facts (d.store (), a).rating == 1);
    check (
        browse.select ({ browse.generation (), c }, selection_mode::extend));
    _leave (d);
  }
  {
    desktop d (app, paths.database);
    auto &browse = d.browse ();
    check (browse.selection () == std::set{ c });
    check (d.open (a));
    wait ([&] { return !d.busy () && d.editor ()->current (); });
    check (d.targets ().versions == std::vector{ a });
    check (d.show ("lighttable"));
    wait ([&] { return d.view () == "lighttable"; });
    check (d.targets ().versions == std::vector{ c });
    check (browse.select ({ browse.generation (), b }));
    check (d.open (a));
    wait ([&] { return !d.busy () && d.editor ()->current (); });
    _sql (d.store (), "CREATE TRIGGER broken BEFORE INSERT ON revisions BEGIN "
                      "SELECT RAISE(ABORT, 'cannot write edit'); END");
    check (d.run ("add_exposure"));
    const auto edit = d.editor ()->current ()->document.editor.accepted ();
    d.close ();
    wait ([] { return _question (); });
    click (_question (), "cancel");
    check (d.window () && d.editor () && browse.selection () == std::set{ b });
    _sql (d.store (), "DROP TRIGGER broken");
    _sql (d.store (),
          "CREATE TRIGGER block_selection BEFORE INSERT ON saved_settings "
          "WHEN NEW.kind='browse' AND NEW.name='selection' "
          "BEGIN SELECT RAISE(ABORT, 'cannot write selection'); END");
    _leave (d);
    check (*document_session::open (d.store (), a).editor.current () == *edit);
  }
  {
    desktop d (app, paths.database);
    check (d.browse ().selection () == std::set{ c });
    _sql (d.store (), "DROP TRIGGER block_selection");
    _leave (d);
  }
  {
    desktop earlier (app, paths.database), later (app, paths.database);
    check (earlier.browse ().selection () == std::set{ c }
           && later.browse ().selection () == std::set{ c });
    check (earlier.browse ().select (earlier.browse ().page (0, 4).cell (1)));
    check (later.browse ().select (later.browse ().page (0, 4).cell (0)));
    _leave (earlier);
    _leave (later);
  }

  settings_store settings (paths.config / "launch.ini");
  settings.override ("ui/welcomed=1");
  settings.override ("backup/days=0");
  const auto launch = [&] (std::optional<desk::opening> request)
    { return _launch (app, paths, settings, std::move (request)); };
  const desk::opening photo{ paths.output, desk::opening::darkroom };
  browse_query all;
  {
    auto d = launch (desk::opening{ paths.output });
    check (d.targets ().versions == std::vector{ b });
    all = d.browse ().filter ();
    _leave (d);
  }
  const auto broken = paths.home / "broken.txt";
  std::ofstream (broken) << "unsupported file";
  for (const bool close : { true, false })
    {
      auto d = launch (desk::opening{ paths.home, desk::opening::darkroom });
      import_files (d, { broken }, true);
      check (d.loading_original () && !d.browse ().size ()
             && d.targets ().versions.empty () && d.run ("rate/5"));
      if (!close)
        {
          wait ([&] { return !d.busy (); });
          check (!d.loading_original () && d.view () == "lighttable"
                 && d.browse ().filter () == all
                 && d.targets ().versions == std::vector{ b }
                 && read_facts (d.store (), b).rating == 4);
        }
      _leave (d);
    }
  {
    auto d = launch (photo);
    import_files (d, { files.front () }, true);
    check (d.targets ().versions.empty () && d.run ("rate/5"));
    wait ([&]
            { return d.editor () && d.editor ()->current () && !d.busy (); });
    check (d.targets ().versions == std::vector{ a }
           && read_facts (d.store (), b).rating == 4);
    check (d.show ("lighttable"));
    wait ([&] { return d.view () == "lighttable"; });
    check (d.targets ().versions == std::vector{ b });
    _leave (d);
  }
  for (const auto *visible : { "b.ppm", "missing.ppm" })
    {
      auto filter = all;
      filter.filters
          = { { parse_rule (collection_property::filename, visible) } };
      std::vector<version_id> before;
      {
        auto d = launch ({});
        check (d.targets ().versions == std::vector{ b });
        _filter (d, filter);
        before = d.targets ().versions;
        check (!d.open (a) && !d.browse ().position (a));
        _leave (d);
      }
      auto d = launch (photo);
      import_files (d, { files.front () }, true);
      wait (
          [&]
            { return d.editor () && d.editor ()->current () && !d.busy (); });
      check (d.targets ().versions == std::vector{ a }
             && d.browse ().edit_target () == a);
      check (d.run ("rate/5") && read_facts (d.store (), a).rating == 5);
      check (d.show ("lighttable"));
      wait ([&] { return d.view () == "lighttable"; });
      check (d.browse ().edit_target () == d.browse ().anchor ()
             && d.browse ().filter () == filter
             && d.targets ().versions == before);
      _filter (d, all);
      check (d.browse ().select ({ d.browse ().generation (), b }));
      _leave (d);
    }
  for (const auto &file : { files.front (), broken })
    {
      auto d = launch (photo);
      import_files (d, { file }, true);
      d.filter (all);
      check (d.browse ().select ({ d.browse ().generation (), c }));
      wait ([&] { return !d.busy (); });
      check (d.view () == "lighttable"
             && d.targets ().versions == std::vector{ c });
      check (d.browse ().select ({ d.browse ().generation (), b }));
      _leave (d);
    }
  const auto folder = paths.home / "other";
  std::filesystem::create_directory (folder);
  _photo (folder, 'e');
  version_id e;
  std::string key;
  {
    auto d = launch (desk::opening{ folder });
    key = collections::session (d)->catalog_key;
    check (!d.browse ().size () && d.targets ().versions.empty ());
    import_files (d, { folder });
    wait ([&] { return !d.busy () && d.browse ().size () == 1; });
    auto &browse = d.browse ();
    const auto row = browse.page (0, 1).cell (0);
    e = row.id;
    check (d.view () == "lighttable" && browse.filename (e) == "e.ppm"
           && d.targets ().versions.empty ());
    check (browse.select (row));
    _leave (d);
  }
  {
    auto snapshot = settings.capture ();
    settings.set_text ("collections", key, "malformed");
    auto d = launch ({});
    check (d.browse ().selection ().empty ()
           && d.targets ().versions.empty ());
    _leave (d);
    settings.restore (*snapshot);
  }
  {
    auto d = launch ({});
    check (d.browse ().size () == 1
           && d.targets ().versions == std::vector{ e });
    const auto drop = _photo (paths.home, 'f');
    auto *grid = d.table ()->widget ();
    gtk_test_widget_wait_for_draw (grid);
    check (copy_transfer (grid, local_files{ drop }));
    check (
        paste_transfer (gtk_widget_get_parent (gtk_widget_get_parent (grid))));
    wait ([&] { return posted (d, "1 photograph imported") && !d.busy (); });
    check (location_versions (d.store (), drop).size () == 1);
    check (d.view () == "lighttable" && d.browse ().size () == 1
           && d.targets ().versions == std::vector{ e });
    check (d.run ("collect/back"));
    wait ([&] { return d.browse ().size () == 4; });
    check (!d.browse ().position (e) && d.targets ().versions.empty ());
    check (d.browse ().select ({ d.browse ().generation (), b }));
    _leave (d);
  }
  const auto other = paths.home / "second.db";
  {
    desk d (app, { other, settings, desktop_parts () });
    import_files (d, files);
    wait ([&] { return !d.busy () && d.browse ().size () == 4; });
    const auto page = d.browse ().page (0, 4);
    check (d.targets ().versions.empty () && page.cell (1).id == b
           && page.cell (3).id == last && d.browse ().select (page.cell (3)));
    _leave (d);
  }
  {
    auto d = launch ({});
    check (d.targets ().versions == std::vector{ b });
    _leave (d);
  }
  {
    desk d (app, { other, settings, desktop_parts () });
    check (d.targets ().versions == std::vector{ last });
    _leave (d);
  }
}
