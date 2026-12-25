/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/profile.h"
#include "ui/bauhaus/controls.h"
#include "ui/gui/desktop/dialogs.h"
#include "ui/libs/file_jobs.hpp"

#include <semaphore>

using namespace dt;
using namespace dt::cases;

namespace
{
// occupies every worker of a desk until it opens
struct gate
{
  struct state
  {
    std::atomic<int> waiting = 0;
    std::counting_semaphore<> open{ 0 };
  };
  std::shared_ptr<state> shared = std::make_shared<state> ();

  explicit gate (desk &d)
  {
    for (int i = 0; i < 3; ++i)
      check (d.workers ()
                 .submit (
                     [s = shared] (std::stop_token)
                       {
                         ++s->waiting;
                         s->open.acquire ();
                       })
                 .has_value ());
    wait ([&] { return shared->waiting == 3; });
  }
  void
  open () const
  {
    shared->open.release (3);
  }
  // while the owner of the workers waits for them
  std::jthread
  open_later () const
  {
    return std::jthread (
        [s = shared]
          {
            g_usleep (50000);
            s->open.release (3);
          });
  }
};

bool
_idle (desk &d)
{
  return !d.busy ();
}

const document_session &
_document (desk &d)
{
  return d.editor ()->current ()->document;
}

// GTK can keep a window beyond its owner, for a launcher or a running
// emission. what is in it must not come back to the catalog
void
_held_window (GtkApplication *app, const profile &paths)
{
  std::vector<GObject *> held;
  {
    cases::desktop d (app, paths.database);
    wait ([&] { return _idle (d); });
    check (d.open (d.browse ().page (0, 1).rows[0].id));
    wait ([&] { return _idle (d); });
    d.jobs ().start (
        "endless",
        [] (std::stop_token stop, job_progress &)
          {
            while (!stop.stop_requested ())
              std::this_thread::yield ();
            return 0;
          },
        [] (std::optional<int>, bool) -> job_report
          { g_error ("finished without a catalog"); });
    d.report ("a message that fades later");
    run_for (.1);
    held.push_back (G_OBJECT (g_object_ref (d.window ())));
    // and some of its content by itself
    find (GTK_WIDGET (d.window ()),
          [&] (GtkWidget *w)
            {
              held.push_back (G_OBJECT (g_object_ref (w)));
              return false;
            });
  }
  run_for (.2);
  for (auto *object : held)
    {
      if (GTK_IS_WIDGET (object))
        {
          g_autoptr (GListModel) controllers
              = gtk_widget_observe_controllers (GTK_WIDGET (object));
          for (guint i = 0; i < g_list_model_get_n_items (controllers); ++i)
            {
              g_autoptr (GObject) c
                  = G_OBJECT (g_list_model_get_item (controllers, i));
              if (GTK_IS_EVENT_CONTROLLER_MOTION (c))
                g_signal_emit_by_name (c, "leave");
            }
        }
    }
  for (auto *object : held)
    g_object_unref (object);
  run_for (.05);
}

// the photograph on screen goes while another one is on its way
void
_switches (GtkApplication *app, const profile &paths)
{
  cases::desktop d (app, paths.database);
  wait ([&] { return _idle (d); });
  const auto rows = d.browse ().page (0, 3).rows;
  check (d.open (rows[0].id));
  wait ([&] { return _idle (d); });
  d.run ("add_exposure");
  wait ([&] { return _idle (d); });
  const auto id = _document (d).editor.current ()->stack.back ().id;
  auto *slider = d.editor ()->exposure_slider (id);
  {
    // decoding waits, and a new choice replaces it
    const gate blocked (d);
    for (int i = 0; i < 6; ++i)
      {
        check (d.open (rows[1 + i % 2].id));
        run_for (.01);
        check (_document (d).version ().id == rows[0].id && d.busy ());
      }
    // the old photograph can still be edited, and is saved before it goes
    auto *track = bauhaus::track (slider);
    auto &actions = d.editor ()->current ()->actions;
    const auto session = _document (d).editor.id ();
    const auto drag = actions.begin (session, id);
    check (drag && track);
    actions.send (session, replace_settings{ id, exposure{ 1.25f }, drag });
    blocked.open ();
    // the gesture ends first. nothing but its end can wake the darkroom
    run_for (.4);
    check (_document (d).version ().id == rows[0].id
           && _document (d).editor.dragging ());
    actions.send (session, end_drag{ *drag });
    wait ([&] { return _document (d).version ().id == rows[2].id; });
  }
  wait ([&] { return _idle (d); });
  check (std::get<exposure> (
             load_revision (d.store (),
                            *find_version (d.store (), rows[0].id)->head)
                 .root->stack.back ()
                 .params)
             .ev
         == 1.25f);

  // leave the view while a photograph, thumbnails and a rendering are due
  for (int i = 0; i < 8; ++i)
    {
      check (d.open (rows[i % 3].id));
      run_for (i * .004);
      check (d.show ("lighttable"));
      run_for (i * .002);
    }
  wait ([&] { return _idle (d); });
}

// the window closes, or the catalog, with work of every kind on its way
void
_closing (GtkApplication *app, const profile &paths)
{
  for (const bool window : { true, false })
    for (const int state : { 0, 1, 2, 3 })
      {
        const auto finished = std::make_shared<bool> (false);
        std::jthread opener;
        std::optional<version_id> edited;
        const float value = 2 + state * .25f + window;
        {
          cases::desktop d (app, paths.database);
          wait ([&] { return _idle (d); });
          const auto rows = d.browse ().page (0, 3).rows;
          check (d.open (rows[0].id));
          wait ([&] { return _idle (d); });
          if (_document (d).editor.current ()->stack.empty ())
            d.run ("add_exposure");
          wait ([&] { return _idle (d); });
          const gate blocked (d);
          if (state == 0) // decoding
            check (d.open (rows[1].id));
          if (state == 1) // rendering, saving
            {
              const auto &item
                  = _document (d).editor.current ()->stack.back ();
              gtk_spin_button_set_value (
                  bauhaus::entry (d.editor ()->exposure_slider (item.id)),
                  value);
              edited = rows[0].id;
              run_for (darkroom::save_bound / 1000. - .02);
            }
          if (state == 2) // exporting
            d.jobs ().start (
                "export", [] (std::stop_token, job_progress &) { return 1; },
                [finished] (std::optional<int>, bool) -> job_report
                  {
                    *finished = true;
                    return {};
                  });
          if (state == 3) // asking
            {
              choose_files (GTK_WIDGET (d.window ()), file_choice::open,
                            "choose",
                            [finished] (file_reply) { *finished = true; });
              wait ([] { return dt::cases::window ("choose"); });
              std::vector<menu_action> entries;
              entries.push_back (
                  { "entry", [finished] { *finished = true; } });
              popup_menu (d.editor ()->widget (), std::move (entries));
            }
          run_for (.03);
          opener = blocked.open_later ();
          if (window)
            {
              gtk_window_close (d.window ());
              check (!d.window () && !d.editor ());
              run_for (.1);
            }
        }
        run_for (.05);
        // the jobs of a closed window still end with the catalog
        check (*finished == (window && state == 2));
        if (edited)
          {
            auto store = catalog_store::read_only (paths.database);
            const auto image
                = load_revision (store, *find_version (store, *edited)->head);
            check (std::get<exposure> (image.root->stack.back ().params).ev
                   == value);
          }
      }
}

// a failure in a callback reaches the user, and the desk goes on
void
_failures (GtkApplication *app, const profile &paths)
{
  cases::desktop d (app, paths.database);
  wait ([&] { return _idle (d); });
  std::vector<menu_action> entries;
  entries.push_back ({ "entry", [] { throw std::runtime_error ("menu"); } });
  auto *menu = popup_menu (d.table ()->widget (), std::move (entries));
  gtk_widget_activate_action (GTK_WIDGET (menu), "prompt.activate", "u", 0);
  wait ([&] { return posted (d, "menu"); });
  check (d.show ("darkroom"));
  wait ([&] { return _idle (d); });
}
}

// a menu and the window below share a frame clock, and GDK on X11 complains
// when both draw in one frame
static GLogWriterOutput
_write (GLogLevelFlags level, const GLogField *fields, gsize n, gpointer data)
{
  for (gsize i = 0; i < n; ++i)
    if (!std::strcmp (fields[i].key, "MESSAGE")
        && std::strstr (static_cast<const char *> (fields[i].value),
                        "gdk_frame_timings_submitted"))
      return G_LOG_WRITER_HANDLED;
  return g_log_writer_default (level, fields, n, data);
}

int
main (int argc, char **argv)
{
  g_log_set_writer_func (_write, nullptr, nullptr);
  profile paths;
  g_set_application_name ("darktable");
  auto *app = gtk_application_new ("org.darktable.test.lifetimes",
                                   G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  std::vector<std::filesystem::path> files;
  for (int i = 0; i < 3; ++i)
    {
      files.push_back (paths.home / (std::to_string (i) + ".tif"));
      write_chart (files.back (), 1 + 2 * i);
    }
  {
    cases::desktop d (app, paths.database);
    import_files (d, files);
    wait ([&] { return _idle (d) && d.browse ().size () == 3; });
  }
  const std::string_view only = argc > 1 ? argv[1] : "";
  if (only.empty () || only == "switches")
    _switches (app, paths);
  if (only.empty () || only == "closing")
    _closing (app, paths);
  if (only.empty () || only == "held")
    _held_window (app, paths);
  if (only.empty () || only == "failures")
    _failures (app, paths);
  run_for (.05);
  check (!gtk_application_get_windows (app));
  g_object_unref (app);
}
