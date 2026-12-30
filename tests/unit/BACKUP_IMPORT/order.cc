/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/backup.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/profile.h"
#include "ui/libs/file_jobs.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <semaphore>

namespace
{
using namespace dt;
using namespace dt::cases;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

void
_saved (const fs::path &file, const std::vector<fs::path> &originals)
{
  auto store = catalog_store::snapshot (file);
  browse_session photos;
  photos.refresh (store);
  check (photos.size () == originals.size ());
  for (const auto &original : originals)
    {
      const auto ids = location_versions (store, original);
      check (ids.size () == 1);
      const auto version = find_version (store, ids.front ()).value ();
      const auto source = pinned_source::read (original).value ().id ();
      check (version.head && version.source == source
             && load_revision (store, *version.head).root->source == source);
    }
}

void
_failed_launch (GtkApplication *app, const profile &paths,
                const fs::path &file)
{
  const auto catalog = paths.home / "launch.db";
  settings_store settings (paths.config / "launch.ini");
  settings.override ("ui/welcomed=1");
  settings.override ("backup/days=0");
  {
    desk d (app, { .catalog = catalog,
                   .settings = settings,
                   .parts = desktop_parts (),
                   .initial = desk::opening{ file.parent_path (),
                                             desk::opening::darkroom } });
    wait ([&] { return !d.busy (); });
    check (d.loading_original () && list_backups (catalog).empty ());
    auto other = catalog_store::existing (catalog);
    catalog_write held (other);
    import_files (d, { file }, true);
    check (d.run ("backup"));
    wait ([&] { return !d.busy (); });
    check (!d.loading_original () && d.view () == "lighttable");
    const auto &log = d.messages ().history ();
    auto failed = std::ranges::find_if (log,
                                        [] (const message &m)
                                          {
                                            return m.level == severity::error
                                                   && m.text.contains (
                                                       "database is locked");
                                          });
    auto backed_up = std::ranges::find_if (
        log, [] (const message &m)
          { return m.text.contains ("catalog backed up"); });
    check (failed < backed_up && backed_up != log.end ());
  }
  const auto copies = list_backups (catalog);
  check (copies.size () == 1);
  _saved (catalog, {});
  _saved (copies.front ().file, {});
}

void
_automatic (GtkApplication *app, const profile &paths, const fs::path &a,
            const fs::path &b)
{
  const auto catalog = paths.home / "automatic.db";
  const auto expired = catalog.string () + ".backup-20200101T000000Z";
  const auto previous = catalog.string () + ".backup-20200102T000000Z";
  {
    catalog_store d (catalog);
    d.backup (expired);
    d.backup (previous);
  }

  // a coincident display label must not suppress the due backup
  const part other{ .start = [] (desk &d) -> std::shared_ptr<void>
                      {
                        d.jobs ().start (
                            "back up the catalog",
                            [] (std::stop_token, job_progress &) { return 1; },
                            [] (auto, bool) { return job_report{}; });
                        return {};
                      } };
  std::vector<const part *> parts{ &other };
  parts.append_range (desktop_parts ());
  settings_store settings (paths.config / "automatic.ini");
  settings.override ("ui/welcomed=1");
  settings.override ("backup/keep=2");
  {
    desk d (app, { catalog, settings, parts });
    unsigned notices = 0;
    auto watch = d.events ().subscribe (
        [&] (const edit_event &event)
          {
            if (const auto *change = std::get_if<catalog_change> (&event))
              {
                check (change->versions.size () == 2);
                ++notices;
              }
          });
    import_files (d, { paths.output });
    const auto jobs = d.jobs ().entries ();
    const auto backup
        = std::ranges::find (jobs, job_kind::backup, &job_entry::kind);
    check (backup != jobs.end () && backup->queued
           && jobs.back ().kind == job_kind::import && jobs.back ().queued);
    wait ([&] { return !d.busy (); });
    check (notices == 1 && d.browse ().size () == 2);
  }
  const auto copies = list_backups (catalog);
  check (copies.size () == 2 && copies.back ().file == previous
         && !fs::exists (expired));
  _saved (copies.front ().file, {});
  _saved (catalog, { a, b });
}

struct held
{
  std::atomic_bool entered = false;
  std::binary_semaphore release{ 0 };

  int
  operator() (std::stop_token stop, job_progress &)
  {
    entered = true;
    check (release.try_acquire_for (10s) && stop.stop_requested ());
    return 42;
  }
};

void
_order (GtkApplication *app, const profile &paths, const fs::path &a,
        const fs::path &b, const fs::path &c)
{
  const auto catalog = paths.home / "order.db";
  const auto canceled = paths.home / "canceled";
  {
    desktop d (app, catalog);
    wait ([&] { return !d.busy (); });
    check (d.run ("backup"));
    d.jobs ().cancel (d.jobs ().entries ().front ().id);
    wait ([&] { return !d.jobs ().busy (); });
    check (posted (d, "backup canceled") && list_backups (catalog).empty ());

    std::vector<std::vector<version_id>> notices;
    auto watch = d.events ().subscribe (
        [&] (const edit_event &event)
          {
            if (const auto *change = std::get_if<catalog_change> (&event))
              notices.push_back (change->versions);
          });
    held first;
    int finishes = 0;
    const auto active = d.jobs ().start (
        "job", std::ref (first),
        [&] (std::optional<int> result, bool stopped)
          {
            check (result == 42 && stopped);
            ++finishes;
            import_files (d, { c });
            return job_report{};
          },
        job_scope::window, job_kind::backup);
    wait ([&] { return first.entered.load (); });
    import_files (d, { c }, import_options{ .copy_to = canceled });
    const auto skip = d.jobs ().entries ().back ().id;
    import_options options{ .metadata = { { "artist", "at submission" } } };
    import_files (d, { a, b }, options);
    options.metadata.clear ();
    check (d.run ("backup"));
    d.jobs ().cancel (skip);
    d.jobs ().cancel (active);

    // even after cancellation both remaining workers must be available
    std::counting_semaphore<2> entered{ 0 }, release{ 0 };
    int unrelated = 0;
    for (int i = 0; i < 2; ++i)
      d.jobs ().start (
          "job",
          [&] (std::stop_token, job_progress &)
            {
              entered.release ();
              check (release.try_acquire_for (5s));
              return 7;
            },
          [&] (std::optional<int> value, bool stopped)
            {
              check (!stopped && value == 7);
              ++unrelated;
              return job_report{};
            });
    check (entered.try_acquire_for (5s) && entered.try_acquire_for (5s));
    auto heartbeat = gtk::idle ([&] { release.release (2); });
    wait ([&] { return unrelated == 2 && posted (d, "import canceled"); });
    const auto jobs = d.jobs ().entries ();
    check (!finishes && notices.empty () && jobs.size () == 3
           && jobs[0].id == active && jobs[0].canceling && jobs[1].queued
           && jobs[2].queued);
    first.release.release ();
    wait ([&] { return !d.busy (); });
    check (finishes == 1 && !fs::exists (canceled));
    check (notices.size () == 2 && notices.front ().size () == 2
           && notices.back ().size () == 1);
    for (auto id : notices.front ())
      check (read_facts (d.store (), id).metadata.at ("artist")
             == "at submission");
  }
  const auto copies = list_backups (catalog);
  check (copies.size () == 1);
  _saved (copies.front ().file, { a, b });
  _saved (catalog, { a, b, c });
}

void
_switch (GtkApplication *app, const profile &paths, const fs::path &file)
{
  const auto old = paths.home / "old.db", next = paths.home / "next.db";
  settings_store settings (paths.config / "switch.ini");
  settings.override ("ui/welcomed=1");
  settings.override ("backup/days=0");
  auto d = std::make_unique<desk> (
      app,
      desk::options{ .catalog = old,
                     .settings = settings,
                     .parts = desktop_parts (),
                     .initial = desk::opening{ file.parent_path (),
                                               desk::opening::darkroom } });
  held first;
  int finishes = 0;
  d->jobs ().start (
      "first", std::ref (first),
      [&] (std::optional<int> result, bool stopped)
        {
          check (result == 42 && stopped && !d->window ());
          ++finishes;
          return job_report{};
        },
      job_scope::catalog, job_kind::backup);
  wait ([&] { return first.entered.load (); });
  import_files (*d, { file }, true);
  check (d->loading_original () && d->jobs ().entries ().back ().queued);
  check (d->run ("backup"));
  bool switched = false;
  d->leave (
      [&]
        {
          check (finishes == 1 && !d->busy ());
          d.reset ();
          d = std::make_unique<desk> (
              app, desk::options{ next, settings, desktop_parts () });
          import_files (*d, { file });
          switched = true;
        });
  check (!d->window () && !switched && !d->run ("backup"));
  auto heartbeat = gtk::idle ([&] { first.release.release (); });
  wait ([&] { return switched && !d->busy (); });
  check (d->browse ().size () == 1);
  d.reset ();
  check (list_backups (old).empty ());
  _saved (old, {});
  _saved (next, { file });
}
}

int
main ()
{
  profile paths;
  g_set_prgname ("darktable");
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.backup", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  g_object_set (gtk_settings_get_default (), "gtk-enable-animations", false,
                nullptr);
  const auto a = paths.output / "a.tif";
  const auto b = paths.output / "b.tif";
  const auto c = paths.home / "c.tif";
  write_chart (a);
  write_chart (b, 3);
  write_chart (c, 6);
  _automatic (app, paths, a, b);
  _order (app, paths, a, b, c);
  _switch (app, paths, c);
  _failed_launch (app, paths, a);
}
