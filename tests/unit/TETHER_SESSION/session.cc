/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/CAMERA/device.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/libs/camera.hpp"

#include <fstream>
#include <source_location>

using namespace dt;
using namespace dt::cases;
using namespace std::chrono_literals;

namespace
{
GtkWidget *
_field (desk &d, std::string_view name)
{
  auto *label = find (d.panels ().widget ("session"),
                      [=] (GtkWidget *w)
                        {
                          return GTK_IS_LABEL (w)
                                 && name == gtk_label_get_text (GTK_LABEL (w));
                        });
  check (label);
  auto *input = gtk_label_get_mnemonic_widget (GTK_LABEL (label));
  check (input);
  return input;
}

std::string
_text (desk &d, std::string_view name)
{
  return gtk_editable_get_text (GTK_EDITABLE (_field (d, name)));
}

void
_set (desk &d, std::string_view name, const char *value)
{
  gtk_editable_set_text (GTK_EDITABLE (_field (d, name)), value);
}

GtkCheckButton *
_skip (desk &d)
{
  auto *box = find (d.panels ().widget ("session"),
                    [] (GtkWidget *w)
                      {
                        return GTK_IS_CHECK_BUTTON (w)
                               && !g_strcmp0 (gtk_check_button_get_label (
                                                  GTK_CHECK_BUTTON (w)),
                                              "skip JPEG files");
                      });
  check (box);
  return GTK_CHECK_BUTTON (box);
}

bool
_pending (desk &d)
{
  return find (GTK_WIDGET (d.window ()),
               [] (GtkWidget *w)
                 {
                   return GTK_IS_LABEL (w) && gtk_widget_get_visible (w)
                          && std::string_view (
                                 gtk_label_get_text (GTK_LABEL (w)))
                                 .starts_with ("unapplied changes");
                 });
}

void
_press (desk &d, const char *name,
        std::source_location site = std::source_location::current ())
{
  auto *window = GTK_WIDGET (d.window ());
  wait (
      [&]
        {
          auto *w = button (window, name);
          return w && gtk_widget_is_sensitive (w);
        },
      5, site);
  click (window, name, site);
}

void
_mount (desk &d)
{
  check (d.panels ().reveal ("import"));
  _press (d, "detect cameras");
  _press (d, "mount camera");
  _press (d, "tethered shoot");
  wait ([&] { return d.view () == "tethering" && !d.busy (); });
  check (d.panels ().reveal ("session") && d.panels ().reveal ("camera"));
}

void
_reenter (desk &d)
{
  check (d.show ("lighttable") && d.show ("tethering"));
  wait ([&] { return d.view () == "tethering" && !d.busy (); });
}

void
_create (desk &d)
{
  _press (d, "create session");
  wait ([&] { return !d.busy (); });
}

version_id
_photo (desk &d, int number, const std::filesystem::path &path,
        std::string_view job)
{
  const auto id = camera::test::swatch (number).id ();
  std::vector<version_id> published;
  auto listener = d.events ().subscribe (
      [&] (const edit_event &event)
        {
          if (const auto *change = std::get_if<catalog_change> (&event))
            published.append_range (change->versions);
        });
  wait ([&] { return !published.empty () && !d.busy (); });
  const auto versions = source_versions (d.store (), id);
  check (versions.size () == 1
         && std::ranges::contains (published, versions.front ()));
  const auto item = read_item (d.store (), versions.front ());
  check (item.facts.metadata.at ("jobcode") == job);
  check (version_location (d.store (), versions.front ()) == path);
  check (pinned_source::read (path)->id () == id);
  return versions.front ();
}
}

int
main ()
{
  profile paths;
  g_log_set_writer_func (popup_log, nullptr, nullptr);
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.session", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  auto source = std::make_shared<camera::test::state> ();
  const auto devices = handoff_part ({}, camera::test::simulated (source));
  const auto all = desktop_parts ();
  std::vector<const part *> parts (all.begin (), all.end ());
  std::ranges::replace (parts, &dt::parts::handoff, &devices);

  const auto selected = paths.home / "studio";
  const auto config = selected / "desktop.ini";
  const auto shared = paths.config / "darktable";
  std::filesystem::create_directory (shared);
  std::ofstream (shared / "camera-gtk4.ini")
      << "[session]\njobcode=other\nfilename=other_{sequence}\n"
         "fps=8\nlabels=iso;speed;\n";
  const auto base = paths.output / "shoots";
  const auto pattern = "take_$(SEQUENCE).$(FILE_EXTENSION)";
  {
    settings_store settings (config);
    settings.override ("ui/welcomed=1");
    settings.override ("backup/days=0");
    settings.set_text ("session", "base_directory_pattern",
                       paths.output.string ());
    settings.set_text ("session", "sub_directory_pattern", "work_$(JOBCODE)");
    desk d (app, { paths.database, settings, parts });
    wait ([&] { return !d.busy (); });
    const auto old = paths.output / "original.ppm";
    copy_original (old, camera::test::swatch (42));
    const auto batch = prepare_imports ({ old }, {}, {});
    const auto previous
        = import_photos (d.store (), d.events (), batch.photos).at (0);
    auto initial_roll = d.browse ().filter ();
    initial_roll.rules
        = { { collection_test{ collection_property::film_roll,
                               comparison::equal, paths.output.string () } } };
    d.filter (initial_roll);
    check (d.browse ().select ({ d.browse ().generation (), previous }));
    _mount (d);
    check (!std::filesystem::exists (paths.output / "work_capture job"));
    const auto initial = _text (d, "jobcode");
    const auto filename = _text (d, "filename");
    _set (d, "directory", base.c_str ());
    _set (d, "jobcode", "studio");
    _set (d, "filename", pattern);
    gtk_check_button_set_active (_skip (d), true);
    _create (d);
    _reenter (d);
    const auto studio = [&]
      {
        check (_text (d, "jobcode") == "studio");
        check (_text (d, "directory") == base);
        check (_text (d, "filename") == pattern);
        check (gtk_check_button_get_active (_skip (d)) && !_pending (d));
      };
    studio ();
    check (initial == "capture job");
    check (filename == "$(YEAR)$(MONTH)$(DAY)_$(SEQUENCE).$(FILE_EXTENSION)");
    gtk_check_button_set_active (_skip (d), false);
    check (_pending (d));
    _set (d, "jobcode", "unsaved");
    check (_pending (d));
    _reenter (d);
    studio ();
    _set (d, "jobcode", "..");
    _create (d);
    studio ();
    _set (d, "filename", "$(SEQUENCE");
    _create (d);
    studio ();
    _set (d, "directory", paths.database.c_str ());
    _create (d);
    studio ();

    // hold a background read so the change is still queued on cancellation
    source->stall = true;
    check (d.run ("lib/live_view/toggle live view"));
    wait ([&] { return source->frames == 1; });
    check (source->entered.try_acquire_for (1s));
    _set (d, "jobcode", "canceled");
    _press (d, "create session");
    _press (d, "cancel");
    studio ();
    _set (d, "jobcode", "abandoned");
    _press (d, "create session");
    check (d.show ("lighttable"));
    source->proceed.release ();
    wait ([&] { return !source->finder; });
    check (d.show ("tethering"));
    wait ([&] { return !d.busy (); });
    studio ();
    check (!std::filesystem::exists (base / "work_canceled"));
    check (!std::filesystem::exists (base / "work_abandoned"));

    const auto studio_roll = base / "work_studio";
    _press (d, "capture");
    const auto first = _photo (d, 1, studio_roll / "take_0001.ppm", "studio");
    check (d.browse ().filter () == initial_roll
           && d.browse ().anchor () == previous);
    _create (d);
    wait ([&] { return d.browse ().selection () == std::set{ first }; });
    _set (d, "jobcode", "field");
    _create (d);

    // an event from the previous visit keeps that visit's sequence
    source->block_listen = true;
    wait ([&] { return !source->block_listen; });
    check (source->entered.try_acquire_for (1s));
    source->event_ready = true;
    source->image
        = [] (const auto &, bool) { return camera::test::swatch (223); };
    check (d.show ("lighttable") && d.show ("tethering"));
    source->proceed.release ();
    _photo (d, 223, base / "work_field/take_0002.ppm", "field");
    source->image = {};
    check (_text (d, "jobcode") == "field");
    source->event_ready = true;
    const auto second
        = _photo (d, 222, base / "work_field/take_0001.ppm", "field");
    check (d.browse ().size () == 1 && d.browse ().anchor () == first);
    _create (d);
    wait ([&] { return d.browse ().selection () == std::set{ second }; });
    check (d.browse ().size () == 2 && d.browse ().anchor () == second);
    _set (d, "jobcode", "saved");
    _set (d, "filename", "legacy_{sequence}");
    gtk_spin_button_set_value (GTK_SPIN_BUTTON (_field (d, "live view fps")),
                               22);
    _press (d, "apply camera preferences");
    check (std::filesystem::exists (selected / "camera-gtk4.ini"));
    check (_pending (d));
    _reenter (d);
    check (_text (d, "jobcode") == "field"
           && _text (d, "filename") == pattern);
    check (d.show ("lighttable"));
    check (d.panels ().reveal ("import"));
    _press (d, "unmount camera");
    _mount (d);
    check (_text (d, "jobcode") == "saved"
           && _text (d, "directory") == paths.output);
    check (_text (d, "filename") == "legacy_{sequence}");
    check (!gtk_check_button_get_active (_skip (d)));
    _set (d, "jobcode", "last");
    _set (d, "filename", "draft_{sequence}");
    _create (d);
    settings.save ();
  }
  {
    settings_store settings (config);
    settings.override ("ui/welcomed=1");
    settings.override ("backup/days=0");
    desk d (app, { paths.database, settings, parts });
    wait ([&] { return !d.busy (); });
    _mount (d);
    check (_text (d, "jobcode") == "last");
    check (gtk_spin_button_get_value_as_int (
               GTK_SPIN_BUTTON (_field (d, "live view fps")))
           == 22);
    check (_text (d, "filename") == "legacy_{sequence}");
    _press (d, "capture");
    _photo (d, 2, paths.output / "work_last/legacy_0001.ppm", "last");
    check (source->opened == 3 && source->clicks == 2);
  }
}
