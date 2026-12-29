/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/catalog_schema/sql.h"
#include "ops/exposure/settings.h"
#include "session/jobs/export_batch.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include "ui/bauhaus/controls.h"
#include "ui/gui/desktop/dialogs.h"
#include "ui/gui/welcome.hpp"

#include <csignal>
#include <semaphore>

using namespace dt;
using namespace dt::cases;

constexpr double bound = darkroom::save_bound / 1000.;
constexpr double slack = 3; // for a machine with busy processors and disk

static const instance_id light{ 1 };

static float
_ev (const edit &image)
{
  return image.stack.front ().params.as<exposure_settings> ().ev;
}

static float
_stored (catalog_store &store, version_id id)
{
  return _ev (*load_revision (store, *find_version (store, id)->head).root);
}

static auto
_when_readable (auto matches)
{
  return [matches]
    {
      try
        {
          return matches ();
        }
      catch (const catalog_error &error)
        {
          if (!error.busy ())
            throw;
          return false;
        }
    };
}

static std::int64_t
_count (catalog_store &store, const char *sql)
{
  statement row (store, sql);
  check (row.step ());
  return row.integer (0);
}

static void
_set (desk &d, float ev)
{
  gtk_spin_button_set_value (
      bauhaus::entry (d.editor ()->exposure_slider (light)), ev);
}

static void
_edit (desk &d, version_id id)
{
  check (d.open (id));
  wait ([&] { return !d.busy () && d.editor ()->current (); });
}

static void
_within_bound (GtkApplication *app, const std::filesystem::path &catalog,
               version_id id)
{
  cases::desktop d (app, catalog);
  auto other = catalog_store::read_only (catalog);
  _edit (d, id);
  _set (d, 1.5f);
  check (_stored (other, id) != 1.5f);
  wait (_when_readable ([&] { return _stored (other, id) == 1.5f; }),
        bound + slack);
  wait ([&] { return !d.editor ()->current ()->document.dirty (); }, slack);
  check (d.messages ().conditions ().empty ());

  // activity without a pause does not postpone the save, and later values
  // follow
  const auto begin = g_get_monotonic_time ();
  const auto before = find_version (other, id)->head;
  float value = 1.5f;
  const auto advanced = _when_readable (
      [&] { return find_version (other, id)->head != before; });
  while (!advanced ())
    {
      _set (d, value += .01f);
      run_for (.05);
      check (g_get_monotonic_time () - begin
             < (bound + slack) * G_TIME_SPAN_SECOND);
    }
  _set (d, 2);
  wait (_when_readable ([&] { return _stored (other, id) == 2; }),
        2 * bound + slack);

  // the end of a gesture has no event of its own
  auto &actions = d.editor ()->current ()->actions;
  const auto session = d.editor ()->current ()->document.editor.id ();
  const auto drag = actions.begin (session, light).value ();
  actions.send (session,
                replace_settings{ light, exposure_settings{ 2.5f }, drag });
  run_for (1.5 * bound);
  check (_stored (other, id) == 2
         && d.editor ()->current ()->document.editor.dragging ());
  actions.send (session, end_drag{ drag });
  wait (_when_readable ([&] { return _stored (other, id) == 2.5f; }),
        bound + slack);

  // undo works across saves and is saved itself
  check (d.run ("undo"));
  wait (_when_readable ([&] { return _stored (other, id) == 2; }),
        bound + slack);
  check (d.run ("redo"));

  // leaving does not wait for the timer, and does not ask
  check (d.show ("lighttable"));
  wait ([&] { return !d.editor (); });
  check (_stored (other, id) == 2.5f);
}

static void
_killed (const char *self, const std::filesystem::path &catalog, version_id id)
{
  g_autoptr (GSubprocess) child = g_subprocess_new (
      G_SUBPROCESS_FLAGS_STDOUT_PIPE, nullptr, self, catalog.c_str (),
      std::to_string (id.value).c_str (), nullptr);
  check (child);
  char ready;
  check (g_input_stream_read (g_subprocess_get_stdout_pipe (child), &ready, 1,
                              nullptr, nullptr)
         == 1);
  {
    auto other = catalog_store::read_only (catalog);
    wait (_when_readable ([&] { return _stored (other, id) == -1.25f; }),
          bound + slack);
  }
  g_subprocess_send_signal (child, SIGKILL);
  g_subprocess_wait (child, nullptr, nullptr);
  check (g_subprocess_get_if_signaled (child));
  catalog_store store (catalog);
  check (_stored (store, id) == -1.25f);
}

static void
_failing (GtkApplication *app, const std::filesystem::path &catalog,
          version_id id)
{
  sqlite3 *raw;
  check (sqlite3_open (catalog.c_str (), &raw) == SQLITE_OK);
  const auto run = [&] (const char *sql)
    {
      check (sqlite3_exec (raw, sql, nullptr, nullptr, nullptr) == SQLITE_OK);
    };
  const auto fail = [&]
    {
      run ("CREATE TRIGGER broken BEFORE INSERT ON revisions BEGIN SELECT "
           "RAISE(ABORT, 'no space left'); END");
    };
  {
    cases::desktop d (app, catalog);
    _edit (d, id);
    fail ();
    _set (d, 3);
    wait ([&] { return !d.messages ().conditions ().empty (); },
          bound + slack);
    const auto shown = [&]
      {
        return find (GTK_WIDGET (d.window ()),
                     [] (GtkWidget *w)
                       {
                         return GTK_IS_LABEL (w) && gtk_widget_get_mapped (w)
                                && std::strstr (
                                    gtk_label_get_text (GTK_LABEL (w)),
                                    "no space left")
                                && gtk_widget_has_css_class (w, "error");
                       });
      };
    check (shown ());
    run_for (.3);
    _set (d, 3.25f);
    check (shown ());

    // a rejected leave must keep the editor and its admitted work
    std::binary_semaphore release{ 0 };
    bool delivered = false;
    d.jobs ().start (
        "held",
        [&] (std::stop_token, job_progress &)
          {
            release.acquire ();
            return 42;
          },
        [&] (std::optional<int> result, bool canceled)
          {
            delivered = !canceled && result == 42;
            confirm (GTK_WIDGET (d.window ()), "selection", "continue?",
                     [] {});
            return job_report{};
          });
    const auto *editor = d.editor ();
    gtk_window_close (d.window ());
    const auto question = []
      {
        auto *windows = gtk_window_get_toplevels ();
        for (guint i = 0; i < g_list_model_get_n_items (windows); ++i)
          {
            g_autoptr (GtkWindow) w
                = GTK_WINDOW (g_list_model_get_item (windows, i));
            if (gtk_window_get_transient_for (w)
                && button (GTK_WIDGET (w), "leave without saving"))
              return w;
          }
        return static_cast<GtkWindow *> (nullptr);
      };
    wait ([&] { return question () != nullptr; });
    auto *first = question ();
    d.close ();
    check (question () == first && d.jobs ().busy ());
    release.release ();
    wait ([&] { return delivered && window ("selection"); });
    click (GTK_WIDGET (window ("selection")), "no");
    check (question () == first);
    click (GTK_WIDGET (first), "cancel");
    check (d.window () && !question () && d.editor () == editor);
    check (d.show ("lighttable"));
    wait ([&] { return question (); });
    click (GTK_WIDGET (question ()), "cancel");
    check (d.editor () == editor && !question ());

    run ("DROP TRIGGER broken");
    click (GTK_WIDGET (d.window ()), "try again");
    wait ([&] { return d.messages ().conditions ().empty () && !shown (); });
    catalog_store store (catalog);
    check (_stored (store, id) == 3.25f);

    // a failure also ends without the user, as soon as saving works
    fail ();
    _set (d, 3.5f);
    wait ([&] { return !d.messages ().conditions ().empty (); },
          bound + slack);
    run ("DROP TRIGGER broken");
    wait ([&] { return d.messages ().conditions ().empty (); },
          2 * bound + slack);
    check (_stored (store, id) == 3.5f);

    // nor does it outlast an undo to what is stored
    fail ();
    _set (d, 3.75f);
    wait ([&] { return !d.messages ().conditions ().empty (); },
          bound + slack);
    check (d.run ("undo"));
    wait ([&] { return d.messages ().conditions ().empty (); },
          2 * bound + slack);
    run ("DROP TRIGGER broken");

    fail ();
    _set (d, 3.75f);
    unsigned left = 0;
    d.leave ([&] { ++left; });
    wait ([&] { return question (); });
    d.close ();
    run ("DROP TRIGGER broken");
    click (GTK_WIDGET (question ()), "try again");
    wait ([&] { return left; });
    check (left == 1 && !d.window () && !d.busy ()
           && _stored (store, id) == 3.75f);
  }

  // another program holds the catalog. the interface goes on meanwhile
  cases::desktop d (app, catalog);
  _edit (d, id);
  run ("BEGIN EXCLUSIVE");
  _set (d, 4);
  std::int64_t longest = 0;
  for (auto last = g_get_monotonic_time (),
            end = last + std::int64_t (1.8 * bound * G_TIME_SPAN_SECOND);
       last < end;)
    {
      g_main_context_iteration (nullptr, false);
      const auto now = g_get_monotonic_time ();
      longest = std::max (longest, now - last);
      last = now;
    }
  // waiting for the catalog is not a failure
  check (d.messages ().conditions ().empty ());
  if (longest > 300 * G_TIME_SPAN_MILLISECOND)
    g_error ("input blocked for %d ms", int (longest / 1000));
  run ("COMMIT");
  wait (
      [&]
        {
          return !d.editor ()->current ()->document.unsaved ()
                 && d.messages ().conditions ().empty ();
        },
      7 * bound);
  sqlite3_close (raw);
}

// the photograph was changed elsewhere since it was opened
static void
_conflict (GtkApplication *app, const std::filesystem::path &catalog,
           version_id id)
{
  cases::desktop d (app, catalog);
  _edit (d, id);
  const auto count = d.browse ().size ();
  {
    catalog_store store (catalog);
    edit_events events;
    auto rival = document_session::open (store, id);
    auto image = *rival.editor.current ();
    cases::set (image.stack.front ().params, &exposure_settings::ev, -2);
    rival.editor.apply (cases::valid (image));
    check (rival.save (store, events));
  }
  _set (d, .5f);
  wait ([&] { return d.browse ().size () == count + 1; }, bound + slack);
  wait ([&] { return !d.busy (); });
  const auto mine = d.editor ()->current ()->document.version ().id;
  check (mine != id && d.browse ().anchor () == mine
         && d.messages ().conditions ().empty ());
  check (posted (d, "the edit changed elsewhere"));
  _set (d, .75f);
  check (d.show ("lighttable"));
  wait ([&] { return !d.editor (); });
  check (_stored (d.store (), id) == -2 && _stored (d.store (), mine) == .75f);
}

// a removal wins over a save that is still to come
static void
_removed (GtkApplication *app, const cases::profile &paths, version_id id)
{
  cases::desktop d (app, paths.database);
  const auto extra = duplicate_version (d.store (), d.events (), id);
  _edit (d, extra);
  _set (d, -3);
  check (remove_version (d.store (), d.events (), extra));
  wait (
      [&]
        {
          return !d.busy ()
                 && d.editor ()->current ()->document.version ().id != extra;
        },
      bound + slack);
  run_for (bound + .2);
  check (!find_version (d.store (), extra)
         && d.messages ().conditions ().empty () && posted (d, "was removed"));
  check (_count (d.store (), "SELECT count(*) FROM versions WHERE removed=0")
         == std::int64_t (d.browse ().size ()));
}

static std::string
_prepare (GtkApplication *app, const std::filesystem::path &catalog)
{
  std::optional<std::string> notice;
  prepare_catalog (app, catalog,
                   [&] (std::string text) { notice = std::move (text); });
  check (!notice);
  wait ([&] { return notice.has_value (); });
  return *notice;
}

static void
_superseded (GtkApplication *app, const cases::profile &paths, version_id id)
{
  const auto revisions = "SELECT count(*) FROM revisions";
  {
    cases::desktop d (app, paths.database);
    _edit (d, id);
    const auto start = _count (d.store (), revisions);
    std::vector<revision_id> heads;
    for (const float ev : { 1.f, 2.f, 3.f })
      {
        _set (d, ev);
        check (d.editor ()->save ());
        wait ([&] { return !d.busy (); });
        heads.push_back (*find_version (d.store (), id)->head);
      }
    // an export queued from the middle one is delivered after later saves
    const auto document = load_revision (d.store (), heads[1]);
    const export_output output{ paths.output / "middle.tif" };
    const auto batch = capture_batch (
        { d.browse ().generation (), { id } },
        [&] (version_id)
          {
            render_options options{ { 0, 0, 5, 3 } };
            return pin_export (
                document.root, document.resources, options, output,
                bind_target ({ DT_COLORSPACE_LIN_REC709, "",
                               DT_INTENT_RELATIVE_COLORIMETRIC, 0, 203 }));
          });
    _set (d, 4);
    check (d.editor ()->save ());
    wait ([&] { return !d.busy (); });
    const auto results = run_batch (
        batch, {},
        [&] (const batch_item &, const file_result &, std::stop_token stop)
          {
            return deliver_handoff (
                d.store (), { "middle", "test", { 1 }, heads[1] },
                { "test", true, [] (const handoff_request &, std::stop_token)
                    { return handoff_status::delivered; } },
                stop);
          });
    check (results.front ().file->status == file_status::delivered
           && results.front ().handoff == handoff_status::delivered);
    check (_count (d.store (), revisions) == start + 4);

    // while a window is open nothing is removed. a second one opens as well
    check (_prepare (app, paths.database).empty ());
    cases::desktop second (app, paths.database, paths.config / "second.ini");
    check (_count (second.store (), revisions) == start + 4
           && second.browse ().size ());
  }
  check (_prepare (app, paths.database).empty ()
         && _prepare (app, paths.home / "none.db").empty ()
         && !std::filesystem::exists (paths.home / "none.db"));
  cases::desktop d (app, paths.database);
  // the photographs, what they started from and the handoff
  check (
      _count (d.store (), revisions)
      == _count (d.store (),
                 "SELECT count(*) FROM (SELECT head r FROM versions WHERE "
                 "head NOTNULL"
                 " UNION SELECT initial FROM versions WHERE initial NOTNULL)")
             + 1);
  check (_stored (d.store (), id) == 4);
  check (_ev (*load_revision (
                   d.store (),
                   *find_handoff (d.store (), "middle")->request.revision)
                   .root)
         == 2);
}

int
main (int argc, char **argv)
{
  g_set_application_name ("darktable");
  if (argc == 3)
    {
      // edit and never leave
      gtk_init ();
      auto *app = gtk_application_new ("org.darktable.test.killed",
                                       G_APPLICATION_NON_UNIQUE);
      check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
      cases::desktop d (app, argv[1]);
      _edit (d, version_id{ std::atoll (argv[2]) });
      _set (d, -1.25f);
      check (write (STDOUT_FILENO, "!", 1) == 1);
      while (true)
        g_main_context_iteration (nullptr, true);
    }

  cases::profile paths;
  auto *app = gtk_application_new ("org.darktable.test.saving",
                                   G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  version_id id;
  {
    const auto file = paths.home / "chart.tif";
    write_chart (file);
    catalog_store store (paths.database);
    edit_events events;
    id = import_source (store, events, file);
    auto doc = document_session::open (store, id);
    auto image = *doc.editor.current ();
    image.stack = { { light, exposure_settings{} } };
    doc.editor.apply (cases::valid (image));
    check (doc.save (store, events));
  }
  // keep the pointer on the canvas so a filmstrip tooltip cannot open
  // during a save (GTK 4.24.2, see tests/unit/support/gtk_x11.h)
  int status;
  check (g_spawn_command_line_sync ("xdotool mousemove 618 208", nullptr,
                                    nullptr, &status, nullptr)
         && !status);
  _within_bound (app, paths.database, id);
  _killed (argv[0], paths.database, id);
  _failing (app, paths.database, id);
  _conflict (app, paths.database, id);
  _removed (app, paths, id);
  _superseded (app, paths, id);
  while (g_main_context_iteration (nullptr, false))
    {
    }
  check (!gtk_application_get_windows (app));
  g_object_unref (app);
}
