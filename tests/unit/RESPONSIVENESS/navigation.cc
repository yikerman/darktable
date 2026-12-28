/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/catalog_schema/sql.h"
#include "ops/exposure/settings.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/bauhaus/controls.h"

#include <format>
#include <fstream>

using namespace dt;
using namespace dt::cases;

static void
_prompt (auto work)
{
  const auto start = g_get_monotonic_time ();
  work ();
  const auto elapsed = (g_get_monotonic_time () - start) / 1000;
  if (elapsed > 300)
    g_error ("input blocked for %ld ms", long (elapsed));
}

static void
_locked (GtkApplication *app, const profile &paths, version_id a, version_id b)
{
  desktop d (app, paths.database);
  check (d.open (a));
  wait ([&] { return !d.busy () && d.editor ()->current (); });
  check (d.run ("add_exposure"));
  wait ([&] { return !d.busy (); });
  const auto image = d.editor ()->current ();
  auto &editor = image->document.editor;
  const auto id = editor.current ()->stack.back ().id;
  image->actions.send (editor.id (),
                       set_exposure{ id, exposure_field::ev, 1 });
  const auto accepted = editor.accepted ();
  const auto drag
      = image->actions.begin (editor.id (), id, exposure_field::ev).value ();
  image->actions.send (editor.id (),
                       set_exposure{ id, exposure_field::ev, 2, drag });
  sqlite3 *lock;
  check (sqlite3_open (paths.database.c_str (), &lock) == SQLITE_OK);
  check (sqlite3_exec (lock, "BEGIN EXCLUSIVE", nullptr, nullptr, nullptr)
         == SQLITE_OK);
  _prompt ([&] { check (d.open (b)); });
  check (!editor.dragging () && editor.current () == accepted);
  _prompt ([&] { check (d.open (a)); });
  check (d.editor ()->current () == image);
  _prompt ([&] { check (d.run ("undo")); });
  check (editor.accepted () != accepted);
  _prompt ([&] { d.close (); });
  check (d.window () && image->document.dirty ());
  _prompt ([&] { run_for (.1); });
  check (sqlite3_exec (lock, "COMMIT", nullptr, nullptr, nullptr)
         == SQLITE_OK);
  sqlite3_close (lock);
  wait ([&] { return !d.window (); });
  check (*document_session::open (d.store (), a).editor.current ()
         == *editor.accepted ());
  check (!find_version (d.store (), b)->head);
}

static void
_preference (desk &d, bool before)
{
  check (d.run ("preferences"));
  wait ([] { return window ("preferences"); });
  auto *dialog = GTK_WIDGET (window ("preferences"));
  auto *toggle = GTK_CHECK_BUTTON (
      find (dialog,
            [] (GtkWidget *w)
              {
                return GTK_IS_CHECK_BUTTON (w)
                       && !g_strcmp0 (
                           gtk_check_button_get_label (GTK_CHECK_BUTTON (w)),
                           "show loading screen between images");
              }));
  check (toggle && gtk_check_button_get_active (toggle) == before);
  gtk_check_button_set_active (toggle, !before);
  click (dialog, "apply");
  wait ([] { return !window ("preferences"); });
}

static bool
_painted (GtkWidget *canvas)
{
  auto *snapshot = gtk_snapshot_new ();
  GTK_WIDGET_GET_CLASS (canvas)->snapshot (canvas, snapshot);
  g_autoptr (GskRenderNode) content = gtk_snapshot_free_to_node (snapshot);
  return content;
}

static void
_delayed (GtkApplication *app, const profile &paths, version_id a,
          version_id b, bool loading_screen)
{
  desktop d (app, paths.database);
  check (d.open (a));
  wait ([&] { return !d.busy () && d.editor ()->current (); });
  auto &room = *d.editor ();
  const auto image = room.current ();
  const auto saved = image->document.editor.current ();
  auto held = gtk::hold (room.exposure_slider (saved->stack.front ().id));
  check (bool (held));
  auto *canvas = room.canvas ();
  gtk_test_widget_wait_for_draw (canvas);
  check (_painted (canvas));
  const auto view = room.view ();
  const auto request = view->accepted ()->id;
  sqlite3 *lock;
  check (sqlite3_open (paths.database.c_str (), &lock) == SQLITE_OK);
  check (sqlite3_exec (lock, "BEGIN EXCLUSIVE", nullptr, nullptr, nullptr)
         == SQLITE_OK);
  _prompt ([&] { check (d.open (b)); });
  _prompt ([&] { run_for (.1); });
  const auto *caption = loading_screen ? "loading `b.tif' ..." : "b.tif";
  check (find (room.widget (),
               [=] (GtkWidget *w)
                 {
                   return GTK_IS_LABEL (w) && gtk_widget_get_mapped (w)
                          && !g_strcmp0 (gtk_label_get_text (GTK_LABEL (w)),
                                         caption);
                 }));
  gtk_test_widget_wait_for_draw (canvas);
  check (_painted (canvas) != loading_screen);
  check (!room.current () && !room.panels () && !canvas_mapping (canvas)
         && !view->current (request) && !view->accepted ());
  check (!d.run ("undo") && d.targets ().versions.empty ());
  gtk_spin_button_set_value (bauhaus::entry (held.get ()), 5);
  check (image->document.editor.current () == saved);
  if (loading_screen)
    {
      _prompt ([&] { send ("key BackSpace"); });
      wait ([&] { return room.current () == image; });
    }
  check (sqlite3_exec (lock, "COMMIT", nullptr, nullptr, nullptr)
         == SQLITE_OK);
  sqlite3_close (lock);
  if (!loading_screen)
    {
      // the read can finish before GTK dispatches the newer choice
      g_usleep (100000);
      check (d.browse ().focus ({ d.browse ().generation (), a }));
    }
  wait ([&] { return !d.busy (); });
  check (room.error ().empty () && room.current () == image
         && room.view ()->accepted () && !room.view ()->current (request));
  check (d.open (b));
  wait ([&] { return !d.busy (); });
  check (room.current ()->document.version ().id == b
         && room.error ().empty ());
  gtk_spin_button_set_value (bauhaus::entry (held.get ()), -2);
  check (room.current ()->document.editor.current ()->stack.empty ());
  _preference (d, loading_screen);
  d.close ();
  wait ([&] { return !d.window (); });
}

static void
_offline (GtkApplication *app, const profile &paths, version_id a,
          version_id b)
{
  desktop d (app, paths.database);
  check (d.open (a));
  wait ([&] { return !d.busy (); });
  const auto file = paths.home / "b.tif", copy = paths.home / "b-copy";
  std::filesystem::rename (file, copy);
  check (d.open (b));
  wait ([&] { return posted (d, "file `b.tif' is not available"); });
  check (!d.editor ()->current ());
  _prompt ([&] { run_for (.1); });
  std::filesystem::rename (copy, file);
  wait ([&] { return !d.busy (); });
  check (d.editor ()->current ()->document.version ().id == b);
  _preference (d, true);
  check (d.open (a));
  wait ([&] { return !d.busy (); });
  std::filesystem::rename (file, copy);
  check (d.open (b) && d.messages ().history ().back ().text == "b.tif");
  wait ([&] { return !d.editor (); }, 14);
  check (d.view () == "lighttable");
  std::filesystem::rename (copy, file);
}

static void
_click (GtkApplication *app, const profile &paths, version_id a, version_id b,
        bool close)
{
  desktop d (app, paths.database);
  check (d.open (a));
  wait ([&] { return !d.busy (); });
  const auto image = d.editor ()->current ();
  auto &editor = image->document.editor;
  send ("windowfocus --sync windowsize %1 1240 930");
  wait (
      [&]
        {
          return gtk_widget_get_height (GTK_WIDGET (d.window ())) >= 900
                 && !d.busy ();
        });
  auto *track = bauhaus::track (
      d.editor ()->exposure_slider (editor.current ()->stack.front ().id));
  gtk_test_widget_wait_for_draw (track);
  graphene_rect_t bounds;
  check (gtk_widget_compute_bounds (track, GTK_WIDGET (d.window ()), &bounds));
  const auto scale = gtk_widget_get_scale_factor (track);
  const auto x = bounds.origin.x + bounds.size.width * (close ? .35 : .7);
  const auto y = bounds.origin.y + bounds.size.height / 2;
  auto *hit
      = gtk_widget_pick (GTK_WIDGET (d.window ()), x, y, GTK_PICK_DEFAULT);
  check (hit && (hit == track || gtk_widget_is_ancestor (hit, track)));
  send (std::format ("mousemove --window %1 {} {} click 1", int (x * scale),
                     int (y * scale)));
  wait (
      [&]
        {
          return editor.dragging () && editor.current () != editor.accepted ();
        });
  const auto clicked = editor.current ();
  if (close)
    {
      d.close ();
      wait ([&] { return !d.window (); });
    }
  else
    {
      check (d.open (b));
      wait ([&] { return !d.busy (); });
    }
  check (*document_session::open (d.store (), a).editor.current ()
         == *clicked);
}

static void
_observer (GtkApplication *app, const profile &paths, version_id a)
{
  desktop d (app, paths.database);
  check (d.open (a));
  wait ([&] { return !d.busy (); });
  const auto image = d.editor ()->current ();
  const auto &editor = image->document.editor;
  check (d.run ("add_exposure"));
  auto subscription = d.events ().subscribe (
      [&] (const edit_event &event)
        {
          if (std::holds_alternative<saved_edit> (event))
            {
              check (d.show ("lighttable"));
              check (d.editor ());
            }
        });
  check (d.editor ()->save ());
  wait ([&] { return !d.editor (); });
  check (*document_session::open (d.store (), a).editor.current ()
         == *editor.accepted ());
}

static void
_discard (GtkApplication *app, const profile &paths, version_id a,
          version_id b)
{
  desktop d (app, paths.database);
  check (d.open (a));
  wait ([&] { return !d.busy (); });
  const auto initial = find_version (d.store (), a)->head;
  sqlite3 *lock;
  check (sqlite3_open (paths.database.c_str (), &lock) == SQLITE_OK);
  const auto sql = [&] (const char *text)
    {
      check (sqlite3_exec (lock, text, nullptr, nullptr, nullptr)
             == SQLITE_OK);
    };
  sql ("CREATE TRIGGER broken BEFORE INSERT ON revisions BEGIN SELECT "
       "RAISE(ABORT, 'no space left'); END");
  check (d.run ("add_exposure") && d.open (b));
  wait ([&] { return !d.messages ().conditions ().empty (); });
  run_for (.1);
  check (d.browse ().anchor () == a && d.editor ()->current ()
         && d.editor ()->current ()->document.unsaved ());
  d.close ();
  const auto discard = []
    {
      auto *windows = gtk_window_get_toplevels ();
      for (guint i = 0; i < g_list_model_get_n_items (windows); ++i)
        {
          g_autoptr (GtkWindow) w
              = GTK_WINDOW (g_list_model_get_item (windows, i));
          if (auto *answer = button (GTK_WIDGET (w), "leave without saving"))
            return answer;
        }
      return static_cast<GtkWidget *> (nullptr);
    };
  wait ([&] { return discard (); });
  sql ("DROP TRIGGER broken");
  sql ("BEGIN EXCLUSIVE");
  run_for (darkroom::save_bound / 1000. + .2);
  _prompt ([&] { g_signal_emit_by_name (discard (), "clicked"); });
  check (!d.window ());
  sql ("COMMIT");
  sqlite3_close (lock);
  check (find_version (d.store (), a)->head == initial);
}

static void
_failed_frame (GtkApplication *app, const profile &paths, version_id a)
{
  const auto path = paths.home / "large.ppm";
  std::ofstream (path) << "P6\n512 512\n255\n"
                       << std::string (3 * 512 * 512, 'X');
  catalog_store store (paths.database);
  edit_events events;
  const auto b = import_source (store, events, path);
  work_queue workers (2);
  auto engine = std::make_shared<render_dispatch> (
      execution_options{ .work_bytes = 65536 });
  darkroom room (app, store, events, workers, nullptr, engine);
  check (room.open (a));
  wait ([&] { return !room.busy (); });
  check (room.current () != nullptr);
  gtk_test_widget_wait_for_draw (room.canvas ());
  check (room.open (b, "large.ppm", false));
  wait ([&] { return !room.busy (); });
  check (!room.error ().empty () && !room.current () && !room.panels ());
  check (!_painted (room.canvas ()) && !canvas_mapping (room.canvas ()));
  check (!find (
      room.widget (),
      [] (GtkWidget *widget)
        {
          return GTK_IS_LABEL (widget) && gtk_widget_get_visible (widget)
                 && !g_strcmp0 (gtk_label_get_text (GTK_LABEL (widget)),
                                "large.ppm");
        }));
}

// switching catalogs releases the old desk inside the leave continuation
static void
_release (GtkApplication *app, const profile &paths, version_id a)
{
  auto d = std::make_unique<desktop> (app, paths.database);
  check (d->open (a));
  wait ([&] { return !d->busy (); });
  check (d->run ("add_exposure"));
  const auto final = d->editor ()->current ()->document.editor.accepted ();
  d->leave ([&] { d.reset (); });
  wait ([&] { return !d; });
  auto reopened = catalog_store::read_only (paths.database);
  check (*document_session::open (reopened, a).editor.current () == *final);
}

int
main ()
{
  profile paths;
  g_log_set_writer_func (popup_log, nullptr, nullptr);
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.responsiveness", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  const auto a = paths.home / "a.tif", b = paths.home / "b.tif";
  write_chart (a);
  write_chart (b, 3);
  catalog_store store (paths.database);
  edit_events events;
  const auto first = import_source (store, events, a);
  const auto next = import_source (store, events, b);
  _locked (app, paths, first, next);
  _delayed (app, paths, first, next, true);
  _delayed (app, paths, first, next, false);
  _offline (app, paths, first, next);
  _click (app, paths, first, next, false);
  _click (app, paths, first, next, true);
  _observer (app, paths, first);
  _discard (app, paths, first, next);
  _failed_frame (app, paths, first);
  _release (app, paths, first);
}
