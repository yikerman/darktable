/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/DESK/steps.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/libs/collect.hpp"
#include "ui/libs/file_jobs.hpp"

#include <fstream>

namespace
{
using namespace dt;
using namespace dt::cases;
namespace fs = std::filesystem;

fs::path
_photo (const fs::path &folder, char name)
{
  fs::create_directories (folder);
  const auto file = folder / (std::string (1, name) + ".ppm");
  std::ofstream (file, std::ios::binary) << "P6\n16 16\n255\n"
                                         << std::string (16 * 16 * 3, name);
  return file;
}

std::vector<collection_rule>
_roll (const fs::path &folder)
{
  return { { collection_test{ collection_property::film_roll,
                              comparison::equal, folder.string () } } };
}

void
_settle (desk &d)
{
  const auto collections = collections::session (d);
  wait ([&] { return !d.busy () && !collections->loading; });
}

void
_drop (desk &d, std::vector<fs::path> files)
{
  auto *surface
      = gtk_widget_get_parent (gtk_widget_get_parent (d.table ()->widget ()));
  check (gtk_widget_get_mapped (surface));
  import_drop (d, std::move (files), surface);
}

void
_leave (desk &d)
{
  bool left = false;
  d.leave ([&] { left = true; });
  wait ([&] { return left; });
}

version_id
_id (desk &d, const fs::path &photo)
{
  const auto versions = location_versions (d.store (), photo);
  check (versions.size () == 1);
  return versions.front ();
}
}

int
main ()
{
  profile paths;
  g_log_set_writer_func (popup_log, nullptr, nullptr);
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.DropRoll", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  const auto first = paths.home / "first";
  const auto second = paths.home / "second";
  const auto third = paths.home / "third";
  const auto a = _photo (first, 'a'), b = _photo (first, 'b');
  const auto e = _photo (second, 'e'), f = _photo (second / "sub", 'f');
  const auto g = _photo (third, 'g'), h = _photo (third, 'h');
  const auto nested = paths.home / "nested";
  const auto near = _photo (nested / "\u00e9\u00e9", 'i');
  const auto far = _photo (nested / "aaa", 'j');
  const auto broken = third / "broken.txt";
  std::ofstream (broken) << "invalid original";

  const auto config = paths.config / "drop.ini";
  const auto preferences = [] (settings_store &settings)
    { settings.override ("ui_last/import_recursive=1"); };
  {
    desktop d (app, paths.database, config, preferences);
    import_files (d, { a, b, g });
    _settle (d);
    const auto collections = collections::session (d);
    auto original = collections->current ();
    original.rules = _roll (first);
    collections->apply (original);
    _settle (d);
    auto &browse = d.browse ();
    const auto b_id = _id (d, b);
    check (browse.size () == 2);
    check (browse.select ({ browse.generation (), b_id }));
    _drop (d, { b });
    _settle (d);
    check (browse.filter () == original
           && d.targets ().versions == std::vector{ b_id });

    _drop (d, { first });
    _settle (d);
    check (browse.filter () == original && d.targets ().versions.empty ());
    check (browse.select ({ browse.generation (), b_id }));

    _drop (d, { broken });
    _settle (d);
    check (browse.filter () == original
           && d.targets ().versions == std::vector{ b_id });

    _drop (d, { h });
    check (d.jobs ().entries ().size () == 1);
    d.jobs ().cancel (d.jobs ().entries ().front ().id);
    _settle (d);
    check (location_versions (d.store (), h).empty ()
           && browse.filter () == original
           && d.targets ().versions == std::vector{ b_id });

    const auto revision = browse.query_revision ();
    std::vector<fs::path> alternating;
    for (int i = 0; i < 12; ++i)
      {
        alternating.push_back (e);
        alternating.push_back (g);
      }
    alternating.insert (alternating.end (), { b, broken });
    _drop (d, std::move (alternating));
    _settle (d);
    check (browse.filter () == original && d.targets ().versions.empty ());
    check (browse.history ().size () >= 2
           && browse.history ()[0].query.rules == _roll (third)
           && browse.history ()[1].query.rules == _roll (second));
    check (browse.query_revision () - revision <= 7);
    check (d.run ("rate/5") && read_facts (d.store (), b_id).rating != 5);

    auto filtered = original;
    filtered.filters
        = { { parse_rule (collection_property::filename, "e.ppm") } };
    collections->apply (filtered);
    _settle (d);
    check (browse.size () == 0);
    _drop (d, { g, second });
    _settle (d);
    check (d.view () == "lighttable"
           && browse.filter ().rules == _roll (second));
    check (browse.filter ().filters == filtered.filters && browse.size () == 1
           && browse.page (0, 1).cell (0).id == _id (d, e));
    check (location_versions (d.store (), f).size () == 1);
    check (browse.history ().front ().query.rules == _roll (third));

    auto unfiltered = browse.filter ();
    unfiltered.filters = original.filters;
    collections->apply (unfiltered);
    _settle (d);
    _drop (d, { nested });
    _settle (d);
    check (browse.filter ().rules == _roll (near.parent_path ())
           && browse.size () == 1
           && browse.page (0, 1).cell (0).id == _id (d, near));
    check (location_versions (d.store (), far).size () == 1);

    auto latest = original;
    latest.rules = _roll (third);
    _drop (d, { a });
    collections->apply (latest);
    _settle (d);
    check (browse.filter () == latest && browse.size () == 1
           && browse.select ({ browse.generation (), _id (d, g) }));
    _leave (d);
  }
  {
    desktop d (app, paths.database, config, preferences);
    _settle (d);
    check (d.browse ().filter ().rules == _roll (third));
    check (d.targets ().versions == std::vector{ _id (d, g) });
    _leave (d);
  }
}
