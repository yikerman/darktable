/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/backup.h"
#include "tests/unit/CAMERA/device.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/import_metadata.hpp"
#include "ui/libs/camera.hpp"

#include <semaphore>

namespace
{
using namespace dt;
using namespace dt::cases;
using namespace std::chrono_literals;

void
_press (GtkWidget *root, const char *name,
        std::source_location site = std::source_location::current ())
{
  wait (
      [&]
        {
          auto *w = button (root, name);
          return w && gtk_widget_is_sensitive (w);
        },
      5, site);
  click (root, name, site);
}

struct hold
{
  std::binary_semaphore done{ 0 };

  explicit hold (desk &d)
  {
    d.jobs ().start (
        "snapshot",
        [this] (std::stop_token, job_progress &)
          {
            check (done.try_acquire_for (10s));
            return 1;
          },
        [] (auto, bool) { return job_report{}; }, job_scope::window,
        job_kind::backup);
    wait ([&] { return !d.jobs ().entries ().front ().queued; });
  }
};

bool
_waiting (desk &d, job_kind first, job_kind second)
{
  const auto jobs = d.jobs ().entries ();
  return jobs.size () == 2 && jobs.front ().kind == first
         && !jobs.front ().queued && jobs.back ().kind == second
         && jobs.back ().queued;
}

int
_warning (desk &d, std::string_view text)
{
  return std::ranges::count_if (
      d.messages ().history (), [&] (const message &m)
        { return m.level == severity::warning && m.text.contains (text); });
}

void
_saved (catalog_store &db, const std::filesystem::path &file, int color)
{
  const auto image = camera::test::swatch (color);
  const auto versions = source_versions (db, image.id ());
  check (versions.size () == 1);
  const auto id = versions.front ();
  const auto v = find_version (db, id);
  check (v && v->head
         && load_revision (db, *v->head).root->source == image.id ());
  check (version_location (db, id) == file
         && pinned_source::read (file) == image);
}

void
_earlier_backup (desk &d, camera::test::state &camera)
{
  hold backup (d);
  camera.block_listen = true;
  wait ([&] { return !camera.block_listen; });
  check (camera.entered.try_acquire_for (1s));
  auto *root = d.view_tools ();
  _press (root, "capture");
  check (_warning (d, "capture not started - wait for the catalog backup") == 1
         && !camera.clicks);
  camera.proceed.release ();
  check (d.jobs ().entries ().size () == 1);
  check (d.run ("lib/live_view/toggle live view"));
  wait ([&] { return camera.frames >= 2; });
  check (d.jobs ().entries ().size () == 1);
  check (d.run ("lib/live_view/toggle live view"));
  wait ([&] { return !camera.finder; });
  backup.done.release ();
  wait ([&] { return !d.busy (); });
  check (!camera.clicks && !camera.downloaded);
}

void
_during_monitor (desk &d, camera::test::state &camera)
{
  camera.block_listen = true;
  wait ([&] { return !camera.block_listen; });
  check (camera.entered.try_acquire_for (1s));
  _press (d.view_tools (), "capture");
  check (d.jobs ().entries ().empty ());
}

void
_intervening_backup (desk &d, camera::test::state &camera)
{
  _during_monitor (d, camera);
  hold backup (d);
  camera.proceed.release ();
  wait ([&] { return _warning (d, "capture not started") == 2; });
  check (d.jobs ().entries ().size () == 1);
  backup.done.release ();
  wait ([&] { return !d.busy (); });
  check (!camera.clicks && !camera.downloaded);

  _during_monitor (d, camera);
  hold earlier (d);
  camera.event_ready = true;
  camera.proceed.release ();
  wait ([&] { return _warning (d, "capture not started") == 3; });
  wait ([&] { return _waiting (d, job_kind::backup, job_kind::import); });
  check (!camera.clicks && !camera.downloaded);
  earlier.done.release ();
  wait ([&] { return d.browse ().size () == 1 && !d.busy (); });
  check (!camera.clicks && camera.downloaded == 1);

  _during_monitor (d, camera);
  camera.event_ready = true;
  camera.proceed.release ();
  wait ([&]
          { return _warning (d, "capture not started") == 4 && !d.busy (); });
  check (!camera.clicks && camera.downloaded == 2 && d.browse ().size () == 1);
  check (_warning (d, "capture not started - receiving a camera file") == 2);
  check (posted (d, "file already imported or skipped")
         && !posted (d, "captured 1"));
}

void
_later_backup (desk &d, camera::test::state &camera,
               const std::filesystem::path &folder)
{
  camera.block_file = true;
  _press (d.view_tools (), "capture");
  wait ([&] { return camera.clicks == 1; });
  check (camera.entered.try_acquire_for (1s));
  check (d.run ("backup"));
  check (_waiting (d, job_kind::import, job_kind::backup));
  check (
      source_versions (d.store (), camera::test::swatch (1).id ()).empty ());
  d.jobs ().cancel (d.jobs ().entries ().front ().id);
  check (_waiting (d, job_kind::import, job_kind::backup));
  camera.proceed.release ();
  wait ([&] { return !d.busy () && d.browse ().size () == 2; });
  check (!posted (d, "camera job canceled") && posted (d, "captured 1 / 1"));
  const auto copies = list_backups (d.store ().file ());
  check (copies.size () == 1 && camera.downloaded == 3 && camera.clicks == 1);
  auto snapshot = catalog_store::snapshot (copies.front ().file);
  for (auto *db : { &d.store (), &snapshot })
    {
      _saved (*db, folder / "0001.ppm", 222);
      _saved (*db, folder / "0002.ppm", 1);
      check (unresolved_handoffs (*db).empty ());
    }
}

void
_storage (desk &d, camera::test::state &camera,
          const std::filesystem::path &folder)
{
  auto *root = d.view_tools ();
  _during_monitor (d, camera);
  _press (root, "cancel");
  camera.event_ready = true;
  camera.proceed.release ();
  wait ([&] { return !camera.event_ready; });

  find (root,
        [] (GtkWidget *child)
          {
            if (GTK_IS_EXPANDER (child))
              gtk_expander_set_expanded (GTK_EXPANDER (child), true);
            return false;
          });
  _press (root, "list files");
  auto *list
      = find (root,
              [] (GtkWidget *w)
                {
                  return GTK_IS_LIST_VIEW (w)
                         && GTK_IS_MULTI_SELECTION (
                             gtk_list_view_get_model (GTK_LIST_VIEW (w)));
                });
  check (list);
  auto *selection = gtk_list_view_get_model (GTK_LIST_VIEW (list));
  wait (
      [&]
        { return g_list_model_get_n_items (G_LIST_MODEL (selection)) == 3; });
  gtk_selection_model_select_item (selection, 1, true);
  gtk_selection_model_select_item (selection, 2, false);
  hold backup (d);
  _press (root, "import selected");
  wait ([&] { return _waiting (d, job_kind::backup, job_kind::import); });
  _press (root, "cancel");
  wait ([&] { return d.jobs ().entries ().size () == 1; });
  check (camera.downloaded == 3);
  _press (root, "import selected");
  wait ([&] { return _waiting (d, job_kind::backup, job_kind::import); });
  camera.block_file = true;
  backup.done.release ();
  wait ([&] { return camera.downloaded == 4; });
  check (camera.entered.try_acquire_for (1s));
  _press (root, "cancel");
  camera.proceed.release ();
  wait ([&] { return !d.busy () && d.browse ().size () == 3; });
  check (camera.clicks == 1 && camera.downloaded == 4);
  _saved (d.store (), folder / "0003.ppm", 180);

  // leaving the view drops its progress but a saved original still needs
  // a recovery message
  const auto bytes = pinned_source (std::array<std::uint8_t, 4>{ 0, 1, 2, 3 });
  camera.image = [bytes] (const auto &, bool) { return bytes; };
  camera.block_file = true;
  _press (root, "import selected");
  wait ([&] { return camera.downloaded == 5; });
  check (camera.entered.try_acquire_for (1s));
  check (d.show ("lighttable"));
  camera.proceed.release ();
  const auto saved = folder / "0004.ppm";
  wait ([&] { return !d.busy () && _warning (d, saved.string ()) == 1; });
  check (pinned_source::read (saved) == bytes
         && source_versions (d.store (), bytes.id ()).empty ());
  check (d.show ("tethering"));
  wait ([&] { return !d.busy (); });
}
}

int
main ()
{
  profile paths;
  g_log_set_writer_func (popup_log, nullptr, nullptr);
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.tether_delivery", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  auto source = std::make_shared<camera::test::state> ();
  const auto devices = handoff_part ({}, camera::test::simulated (source));
  const auto all = desktop_parts ();
  std::vector<const part *> parts (all.begin (), all.end ());
  std::ranges::replace (parts, &dt::parts::handoff, &devices);
  settings_store settings (paths.config / "desktop.ini");
  settings.override ("ui/welcomed=1");
  settings.override ("backup/days=0");
  settings.set (ingest::base, paths.output.string ());
  settings.set (ingest::folder, std::string ("studio"));
  settings.set (ingest::filename,
                std::string ("$(SEQUENCE).$(FILE_EXTENSION)"));
  desk d (app, { paths.database, settings, parts });
  wait ([&] { return !d.busy (); });
  check (d.panels ().reveal ("import"));
  auto *window = GTK_WIDGET (d.window ());
  _press (window, "detect cameras");
  _press (window, "mount camera");
  _press (window, "tethered shoot");
  wait ([&] { return d.view () == "tethering" && !d.busy (); });
  check (d.panels ().reveal ("camera"));
  _earlier_backup (d, *source);
  _intervening_backup (d, *source);
  _later_backup (d, *source, paths.output / "studio");
  _storage (d, *source, paths.output / "studio");
  check (source->opened == 1);

  // a consumed notification remains owned by the mount on a view switch
  hold pending (d);
  source->image
      = [] (const auto &, bool) { return camera::test::swatch (121); };
  source->event_ready = true;
  wait ([&] { return _waiting (d, job_kind::backup, job_kind::import); });
  check (d.show ("lighttable"));
  pending.done.release ();
  wait ([&] { return !d.busy (); });
  check (source->downloaded == 6);
  _saved (d.store (), paths.output / "studio/0005.ppm", 121);
  check (d.show ("tethering"));
  wait ([&] { return !d.busy (); });

  hold backup (d);
  source->event_ready = true;
  wait ([&] { return _waiting (d, job_kind::backup, job_kind::import); });
  bool closed = false;
  d.leave ([&] { closed = true; });
  backup.done.release ();
  wait ([&] { return closed; });
  check (source->closed == 1 && source->clicks == 1
         && source->downloaded == 6);
}
