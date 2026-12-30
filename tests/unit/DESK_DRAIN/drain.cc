/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/activity.h"
#include "session/jobs/export_batch.h"
#include "session/prepare_import.h"
#include "tests/unit/CAMERA/device.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/libs/camera.hpp"
#include "ui/libs/share_panel.hpp"

#include <atomic>
#include <chrono>
#include <semaphore>
#include <thread>

namespace
{
using namespace dt;
using namespace dt::cases;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

// keep two of the three workers occupied so a fence can observe publication
// before the owner has taken the result
void
_pending (desk &d, const auto &submit)
{
  std::counting_semaphore<2> entered{ 0 }, release{ 0 };
  const auto hold = [&] (std::stop_token)
    {
      entered.release ();
      release.acquire ();
    };
  auto a = d.workers ().submit (hold);
  auto b = d.workers ().submit (hold);
  entered.acquire ();
  entered.acquire ();
  submit ();
  auto fence = d.workers ().submit ([] (std::stop_token) {});
  fence->get ();
  release.release (2);
  a->get ();
  b->get ();
  check (d.jobs ().busy ());
}

version_id
_photo (desk &d, const fs::path &file)
{
  wait ([&] { return !d.busy (); });
  write_chart (file);
  const auto id = import_photos (d.store (), d.events (),
                                 std::array{ prepare_import (file) })
                      .front ();
  wait ([&] { return !d.busy (); });
  check (d.browse ().select ({ d.browse ().generation (), id }));
  wait ([&] { return !d.busy (); });
  return id;
}

enum class delivery_case
{
  live,
  pending,
  canceled,
  sidecar,
  share
};

void
_delivery (GtkApplication *app, const profile &paths, delivery_case how)
{
  const auto name = "out" + std::to_string (int (how));
  const auto catalog = paths.home / (name + ".db");
  const auto file = paths.home / (name + ".tif");
  auto d = std::make_unique<desktop> (app, catalog);
  const auto id = _photo (*d, file);
  auto settings = default_export ();
  settings.pattern = (paths.output / name).string ();
  settings.size = { size_unit::pixels, 4, 0 };
  settings.clipboard = how != delivery_case::live;
  if (how == delivery_case::share)
    settings.destination = export_destination::email;
  d->settings ().set_text ("plugins/lighttable/export", "current",
                           encode_export (settings));
  auto *clipboard = gtk_widget_get_clipboard (GTK_WIDGET (d->window ()));
  gdk_clipboard_set_text (clipboard, "untouched");
  auto before = gtk::hold (gdk_clipboard_get_content (clipboard));
  unsigned records = 0;
  auto notice = d->events ().subscribe (
      [&] (const edit_event &event)
        {
          if (const auto *batch = std::get_if<catalog_change> (&event))
            if (std::ranges::contains (batch->versions, id))
              ++records;
        });
  const bool sidecar = how == delivery_case::sidecar;
  _pending (*d, [&] { check (d->run (sidecar ? "export/xmp" : "export")); });
  const bool written = !sidecar && how != delivery_case::share;
  check (fs::is_regular_file (paths.output / (name + ".jpg")) == written);
  check (fs::is_regular_file (file.string () + ".xmp") == sidecar);
  check (!read_activity (d->store (), id).exported);
  if (how == delivery_case::live)
    wait ([&] { return !d->jobs ().busy (); });
  else if (how == delivery_case::canceled)
    d->jobs ().cancel (d->jobs ().entries ().front ().id);
  d->close ();
  check (!d->window ());
  wait ([&] { return !d->busy (); });
  d.reset ();
  auto reopened = catalog_store::read_only (catalog);
  check (read_activity (reopened, id).exported.has_value () == written);
  check (records == unsigned (written));
  check (!window ("share photographs"));
  check (gdk_clipboard_get_content (clipboard) == before.get ());
}

void
_selection (GtkApplication *app, const profile &paths)
{
  const auto catalog = paths.home / "selection.db";
  auto d = std::make_unique<desktop> (
      app, catalog, paths.config / "delete.ini",
      [] (settings_store &s)
        {
          s.override ("storage/ask_before_delete=0");
          s.override ("storage/send_to_trash=0");
        });
  const auto path = paths.home / "original.tif";
  const auto id = _photo (*d, path);
  const auto sibling = duplicate_version (d->store (), d->events (), id);
  wait ([&] { return !d->busy (); });
  check (d->browse ().select ({ d->browse ().generation (), id }));
  wait ([&] { return !d->busy (); });
  _pending (*d, [&] { check (d->run ("image/delete")); });
  check (find_version (d->store (), id).has_value ());
  d->close ();
  wait ([&] { return !d->busy (); });
  d.reset ();
  auto reopened = catalog_store::read_only (catalog);
  check (!find_version (reopened, id) && find_version (reopened, sibling));
  check (fs::is_regular_file (path));
}

void
_removal (GtkApplication *app, const profile &paths, bool worker_failure)
{
  const std::string name = worker_failure ? "failed" : "reentered";
  const auto catalog = paths.home / (name + ".db");
  auto d = std::make_unique<desktop> (
      app, catalog, paths.config / (name + ".ini"),
      [] (settings_store &s)
        {
          s.override ("storage/ask_before_delete=0");
          s.override ("storage/send_to_trash=0");
        });
  wait ([&] { return !d->busy (); });
  const auto a = paths.home / (name + "-a.tif");
  const auto b = paths.home / (name + "-b.tif");
  write_chart (a, 1);
  write_chart (b, 2);
  import_photos (d->store (), d->events (),
                 std::array{ prepare_import (a), prepare_import (b) });
  wait ([&] { return !d->busy (); });
  const auto page = d->browse ().page (0, 2);
  const auto first = page.cell (0).id, second = page.cell (1).id;
  fs::remove (a);
  fs::remove (b);
  check (d->run ("select/all") && d->run ("image/delete"));
  wait ([] { return window ("deletion error"); });
  auto answer = []
    { click (GTK_WIDGET (window ("deletion error")), "remove from library"); };
  unsigned publications = 0;
  auto observe = d->events ().subscribe (
      [&] (const edit_event &event)
        {
          if (auto *change = std::get_if<catalog_change> (&event);
              change && !change->versions.empty ())
            {
              check (change->versions == std::vector{ first });
              ++publications;
              if (!worker_failure)
                d->close ();
            }
        });
  if (worker_failure)
    {
      // force only the continuation's catalog open to fail
      const auto alias = paths.home / "alias.db";
      fs::create_hard_link (catalog, alias);
      _pending (*d, answer);
      fs::remove (alias);
      wait ([&] { return !d->jobs ().busy (); });
      check (posted (*d, "without hard links"));
      d->close ();
    }
  else
    answer ();
  wait ([&] { return !d->busy (); });
  check (publications == 1);
  check (!d->window () && !window ("deletion error"));
  d.reset ();
  auto reopened = catalog_store::read_only (catalog);
  check (!find_version (reopened, first) && find_version (reopened, second));
}

void
_queued (GtkApplication *app, const profile &paths)
{
  const auto catalog = paths.home / "held.db";
  const auto config = paths.config / "held.ini";
  auto d = std::make_unique<desktop> (app, catalog, config);
  wait ([&] { return !d->busy (); });
  auto retained = gtk::hold (d->window ());
  d->settings ().set_text ("local", "sentinel", "closed");
  std::counting_semaphore<3> entered{ 0 }, release{ 0 };
  std::atomic<unsigned> stopped = 0, unexpected = 0;
  unsigned ui = 0;
  const auto finish = [&] (std::optional<int>, bool) -> job_report
    {
      ++ui;
      return { "late" };
    };
  for (int i = 0; i < 3; ++i)
    d->jobs ().start (
        "held",
        [&] (std::stop_token stop, job_progress &)
          {
            entered.release ();
            check (release.try_acquire_for (5s));
            if (stop.stop_requested ())
              ++stopped;
            return 42;
          },
        finish);
  for (int i = 0; i < 3; ++i)
    entered.acquire ();
  d->jobs ().start (
      "queued",
      [&] (std::stop_token, job_progress &)
        {
          ++unexpected;
          return 0;
        },
      finish);
  auto *bar = find (
      GTK_WIDGET (d->window ()),
      [] (GtkWidget *w)
        {
          return GTK_IS_PROGRESS_BAR (w)
                 && !g_strcmp0 (
                     gtk_progress_bar_get_text (GTK_PROGRESS_BAR (w)), "held");
        });
  check (bar);
  auto cancel = gtk::hold (gtk_widget_get_next_sibling (bar));
  const auto connected = [&]
    {
      return g_signal_has_handler_pending (
          cancel.get (), g_signal_lookup ("clicked", GTK_TYPE_BUTTON), 0,
          false);
    };
  check (connected ());
  unsigned callbacks = 0;
  bool heartbeat = false;
  auto next = gtk::idle (
      [&]
        {
          heartbeat = true;
          release.release (3);
        });
  d->leave (
      [&]
        {
          check (heartbeat && stopped == 3 && !unexpected && !ui
                 && !d->busy ());
          ++callbacks;
          d.reset ();
          check (settings_store (config).text ("local", "sentinel")
                 == "closed");
          auto reopened = catalog_store::existing (catalog);
        });
  check (!d->window () && !callbacks && !heartbeat);
  d->close ();
  d->leave ([&] { ++callbacks; });
  check (!d->run ("backup"));
  check (!d->workers ().submit ([] (std::stop_token) {}));
  bool accepted = false;
  try
    {
      d->jobs ().start (
          "new",
          [&] (std::stop_token, job_progress &)
            {
              ++unexpected;
              return 0;
            },
          finish);
      accepted = true;
    }
  catch (const std::runtime_error &)
    {
    }
  check (!accepted);
  wait ([&] { return !d; });
  check (callbacks == 1 && !ui && !unexpected && !connected ());
}

void
_from_finish (GtkApplication *app, const profile &paths)
{
  auto d = std::make_unique<desktop> (app, paths.home / "callback.db");
  wait ([&] { return !d->busy (); });
  bool returned = false;
  auto work = [] (std::stop_token, job_progress &) { return 42; };
  auto stale = [] (std::optional<int>, bool) -> job_report
    { g_error ("detached job receiver"); };
  _pending (*d,
            [&]
              {
                d->jobs ().start (
                    "close", work,
                    [&] (std::optional<int> value, bool canceled)
                      {
                        check (value == 42 && !canceled && d->jobs ().busy ());
                        d->leave (
                            [&]
                              {
                                check (returned && posted (*d, "job failure"));
                                d.reset ();
                              });
                        check (!d->window ());
                        returned = true;
                        return job_report{};
                      });
                d->jobs ().start (
                    "error", [] (std::stop_token, job_progress &) -> int
                      { throw std::runtime_error ("job failure"); }, stale);
                d->jobs ().start ("late", work, stale);
              });
  wait ([&] { return !d; });
}

void
_share (GtkApplication *app, const profile &paths)
{
  auto d = std::make_unique<desktop> (app, paths.home / "share.db");
  const auto id = _photo (*d, paths.home / "share.tif");
  auto settings = default_export ();
  settings.pattern = (paths.output / "mail").string ();
  auto batches = capture_exports (d->store (), std::array{ id },
                                  std::array{ settings });
  auto parent = gtk::hold (d->window ());
  std::atomic<unsigned> sends = 0;
  share::services local;
  local.draft = [&] (const auto &, std::stop_token)
    {
      ++sends;
      return handoff_status::delivered;
    };
  share::show (d->window (), d->workers (), d->opened ().catalog,
               std::move (batches.front ()), local, {},
               export_destination::email);
  wait ([] { return window ("share photographs"); });
  auto sheet = gtk::hold (window ("share photographs"));
  std::counting_semaphore<3> entered{ 0 }, release{ 0 };
  for (int i = 0; i < 3; ++i)
    check (bool (d->workers ().submit (
        [&] (std::stop_token)
          {
            entered.release ();
            check (release.try_acquire_for (5s));
          })));
  for (int i = 0; i < 3; ++i)
    entered.acquire ();
  click (GTK_WIDGET (sheet.get ()), "open mail draft");
  d->close ();
  const bool hidden = !gtk_widget_get_mapped (GTK_WIDGET (sheet.get ()));
  release.release (3);
  wait ([&] { return !d->busy (); });
  d.reset ();
  check (hidden && !sends);
}

void
_camera (GtkApplication *app, const profile &paths)
{
  const auto source = std::make_shared<camera::test::state> ();
  const auto devices = handoff_part ({}, camera::test::simulated (source));
  const auto all = desktop_parts ();
  std::vector<const part *> parts (all.begin (), all.end ());
  std::ranges::replace (parts, &dt::parts::handoff, &devices);
  settings_store settings (paths.config / "camera.ini");
  settings.override ("ui/welcomed=1");
  settings.override ("backup/days=0");
  desk d (app, { paths.home / "camera.db", settings, parts });
  wait ([&] { return !d.busy (); });
  check (d.panels ().reveal ("import"));
  auto *root = GTK_WIDGET (d.window ());
  for (const char *name :
       { "detect cameras", "mount camera", "tethered shoot" })
    {
      wait (
          [&]
            {
              auto *w = button (root, name);
              return w && gtk_widget_is_sensitive (w);
            });
      click (root, name);
    }
  wait ([&] { return d.view () == "tethering" && source->opened == 1; });
  source->stall = true;
  check (d.run ("lib/live_view/toggle live view"));
  wait ([&] { return source->frames == 1; });
  check (source->entered.try_acquire_for (std::chrono::seconds (1)));
  bool done = false;
  d.leave (
      [&]
        {
          check (source->closed == 1 && !source->finder);
          done = true;
        });
  check (!done);
  source->proceed.release ();
  wait ([&] { return done; });
}
}

int
main ()
{
  profile paths;
  g_set_prgname ("darktable");
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.drain", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  g_log_set_writer_func (popup_log, nullptr, nullptr);
  g_object_set (gtk_settings_get_default (), "gtk-enable-animations", false,
                nullptr);
  _removal (app, paths, true);
  _removal (app, paths, false);
  _queued (app, paths);
  _from_finish (app, paths);
  for (auto how :
       { delivery_case::live, delivery_case::pending, delivery_case::canceled,
         delivery_case::sidecar, delivery_case::share })
    _delivery (app, paths, how);
  _selection (app, paths);
  _share (app, paths);
  _camera (app, paths);
}
