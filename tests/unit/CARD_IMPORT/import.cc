/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/photo_groups.h"
#include "tests/unit/CAMERA/device.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/import_metadata.hpp"
#include "ui/libs/camera.hpp"

using namespace dt;
using namespace dt::cases;
using namespace std::chrono_literals;

namespace
{
using camera::test::swatch;
constexpr auto title = "copy & import from camera";

void
_press (GtkWidget *root, const char *name)
{
  wait (
      [&]
        {
          auto *w = button (root, name);
          return w && gtk_widget_is_sensitive (w);
        });
  click (root, name);
}

GtkWidget *
_open (GtkWidget *root)
{
  _press (root, title);
  wait ([] { return window (title); });
  auto *dialog = GTK_WIDGET (window (title));
  wait ([&] { return gtk_widget_is_sensitive (button (dialog, title)); });
  return dialog;
}

GtkSelectionModel *
_list (GtkWidget *dialog)
{
  auto *list
      = find (dialog, [] (GtkWidget *w) { return GTK_IS_LIST_VIEW (w); });
  check (list);
  return gtk_list_view_get_model (GTK_LIST_VIEW (list));
}

GtkCheckButton *
_toggle (GtkWidget *dialog, const char *label)
{
  auto *box = find (
      dialog,
      [label] (GtkWidget *w)
        {
          return GTK_IS_CHECK_BUTTON (w)
                 && !g_strcmp0 (
                     gtk_check_button_get_label (GTK_CHECK_BUTTON (w)), label);
        });
  check (box);
  return GTK_CHECK_BUTTON (box);
}

GtkEditable *
_field (GtkWidget *dialog, const char *name)
{
  auto *label = find (dialog,
                      [name] (GtkWidget *w)
                        {
                          return GTK_IS_LABEL (w)
                                 && !g_strcmp0 (
                                     gtk_label_get_text (GTK_LABEL (w)), name);
                        });
  check (label);
  auto *entry = gtk_label_get_mnemonic_widget (GTK_LABEL (label));
  check (entry && GTK_IS_EDITABLE (entry));
  return GTK_EDITABLE (entry);
}

std::string
_name (GtkSelectionModel *model, guint i)
{
  g_autoptr (GtkStringObject) row
      = GTK_STRING_OBJECT (g_list_model_get_item (G_LIST_MODEL (model), i));
  check (row);
  return gtk_string_object_get_string (row);
}

std::vector<std::string>
_chosen (GtkSelectionModel *model)
{
  std::vector<std::string> selected;
  for (guint i = 0; i < g_list_model_get_n_items (G_LIST_MODEL (model)); ++i)
    if (gtk_selection_model_is_selected (model, i))
      selected.push_back (_name (model, i));
  return selected;
}

void
_queued (desk &d, const camera::test::state &source)
{
  std::binary_semaphore entered{ 0 }, release{ 0 };
  d.jobs ().start (
      "backup",
      [&] (std::stop_token, job_progress &)
        {
          entered.release ();
          check (release.try_acquire_for (10s));
          return 1;
        },
      [] (auto, bool) { return job_report{}; }, job_scope::window,
      job_kind::backup);
  auto *root = GTK_WIDGET (d.window ());
  auto *dialog = _open (root);
  check (entered.try_acquire_for (2s));
  click (dialog, title);
  auto jobs = d.jobs ().entries ();
  check (jobs.size () == 2 && jobs.back ().kind == job_kind::import
         && jobs.back ().queued);
  d.show ("tethering");
  check (d.view () == "lighttable" && posted (d, "camera import in progress"));
  d.jobs ().cancel (jobs.back ().id);
  wait ([&] { return posted (d, "0/3 imported - camera import canceled"); });
  check (source.downloaded == 0 && d.jobs ().entries ().size () == 1);
  dialog = _open (root);
  click (dialog, "cancel");
  release.release ();
  wait ([&] { return !d.busy (); });
}

void
_sorted (desk &d, camera::test::state &source,
         const std::filesystem::path &output)
{
  auto *root = GTK_WIDGET (d.window ());
  source.files
      = { { { "/B", "other.ppm" }, 117 }, { { "/A", "other.ppm" }, 117 },
          { { "/C", "other.ppm" }, 118 }, { { "/D", "pair.JPG" }, 119 },
          { { "/D", "pair.dNg" }, 119 },  { { "/D", "alone.jpg" } } };
  source.image = [] (const camera::object &file, bool)
    {
      if (file.folder == "/D")
        return swatch (file.name == "pair.JPG"   ? 41
                       : file.name == "pair.dNg" ? 42
                                                 : 43);
      return swatch (file.folder == "/A" ? 31 : file.folder == "/B" ? 32 : 33);
    };
  d.settings ().set_text ("import", "ignore_jpeg", "1");
  auto *dialog = _open (root);
  auto *model = _list (dialog);
  check (g_list_model_get_n_items (G_LIST_MODEL (model)) == 6);
  const std::vector<std::string> fresh{ "/C/other.ppm", "/D/alone.jpg",
                                        "/D/pair.JPG", "/D/pair.dNg" };
  check (_chosen (model) == fresh);
  click (dialog, "select all");
  check (_chosen (model).size () == 6);
  click (dialog, "select new");
  check (_chosen (model) == fresh);
  auto *raw = _toggle (dialog, "ignore non-raw images");
  gtk_check_button_set_active (raw, true);
  check (_chosen (model) == std::vector<std::string>{ "/D/pair.dNg" }
         && g_list_model_get_n_items (G_LIST_MODEL (model)) == 1);
  gtk_check_button_set_active (raw, false);
  check (_chosen (model) == fresh && source.downloaded == 1);
  gtk_selection_model_select_item (model, 0, true);
  gtk_selection_model_select_item (model, 1, false);
  click (dialog, "modified");
  check (_name (model, 0) == "/D/alone.jpg");
  check (_chosen (model)
         == std::vector<std::string>{ "/A/other.ppm", "/B/other.ppm" });
  click (dialog, "modified");
  check (_chosen (model)
         == std::vector<std::string>{ "/B/other.ppm", "/A/other.ppm" });
  auto *rules
      = find (dialog, [] (GtkWidget *w) { return GTK_IS_EXPANDER (w); });
  check (rules);
  gtk_expander_set_expanded (GTK_EXPANDER (rules), true);
  gtk_check_button_set_active (_toggle (dialog, "keep original filename"),
                               false);
  gtk_check_button_set_active (_toggle (dialog, "keep this window open"),
                               true);
  auto *date = _field (dialog, "override today's date");
  gtk_editable_set_text (date, "bad");
  click (dialog, title);
  check (window (title) && source.downloaded == 1);
  gtk_editable_set_text (date, "2024:02:29");
  gtk_editable_set_text (_field (dialog, "import job"), "river");
  for (const char *pattern : { "$(YEA", "../escape", "/outside" })
    {
      gtk_editable_set_text (_field (dialog, "filmroll name"), pattern);
      click (dialog, title);
      check (window (title) && source.downloaded == 1
             && d.settings ().get (ingest::folder) == "$(JOBCODE)");
    }
  gtk_editable_set_text (_field (dialog, "filmroll name"),
                         "$(JOBCODE)/$(YEAR)");
  gtk_editable_set_text (_field (dialog, "file naming pattern"),
                         "$(FILE_NAME");
  click (dialog, title);
  check (window (title) && source.downloaded == 1
         && d.settings ().get (ingest::filename) == ingest::filename.initial);
  gtk_editable_set_text (_field (dialog, "file naming pattern"),
                         "$(DAY)_$(SEQUENCE).$(FILE_EXTENSION)");
  click (dialog, title);
  wait (
      [&]
        {
          return d.browse ().size () == 3 && gtk_widget_is_sensitive (rules);
        });
  check (window (title) && !*gtk_editable_get_text (date)
         && _chosen (model).empty ());
  check (pinned_source::read (output / "river/2024/29_0001.ppm")
         == swatch (31));
  check (pinned_source::read (output / "river/2024/29_0002.ppm")
         == swatch (32));
  const auto id = source_versions (d.store (), swatch (31).id ()).at (0);
  const auto facts = read_facts (d.store (), id);
  check (facts.rating == 2 && facts.metadata.at ("creator") == "Sam"
         && facts.metadata.at ("preserved_filename") == "other.ppm");
  check (!capture_output_variables (d.store (), id)
              .metadata.contains ("Xmp.darktable.image_id"));
  click (dialog, "name");
  click (dialog, "select new");
  check (_chosen (model) == fresh);
  gtk_check_button_set_active (_toggle (dialog, "keep this window open"),
                               false);
  gtk_editable_set_text (date, "2025:05:01");
  click (dialog, title);
  wait ([&] { return d.browse ().size () == 7 && !window (title); });
  check (pinned_source::read (output / "river/2025/01_0001.ppm")
         == swatch (33));
  check (pinned_source::read (output / "river/2025/01_0002.jpg")
         == swatch (43));
  check (pinned_source::read (output / "river/2025/01_0003.JPG")
         == swatch (41));
  check (pinned_source::read (output / "river/2025/01_0003.dNg")
         == swatch (42));
  dialog = _open (root);
  model = _list (dialog);
  check (_chosen (model) == std::vector<std::string>{ "/D/alone.jpg" });
  gtk_check_button_set_active (_toggle (dialog, "select only new images"),
                               false);
  click (dialog, "cancel");
  dialog = _open (root);
  check (_chosen (_list (dialog)).size () == 6 && source.downloaded == 7);
  gtk_check_button_set_active (_toggle (dialog, "select only new images"),
                               true);
  check (_chosen (_list (dialog))
         == std::vector<std::string>{ "/D/alone.jpg" });
  click (dialog, "cancel");
  const auto version = source_versions (d.store (), swatch (33).id ()).at (0);
  remove_versions (d.store (), d.events (), std::array{ version });
  dialog = _open (root);
  check (_chosen (_list (dialog))
         == std::vector<std::string>{ "/C/other.ppm", "/D/alone.jpg" });
  click (dialog, "cancel");
}

void
_cancel (desk &d, camera::test::state &source)
{
  auto *root = GTK_WIDGET (d.window ());
  auto *dialog = _open (root);
  source.image = [] (const auto &, bool) { return swatch (71); };
  source.block_file = true;
  click (dialog, title);
  wait ([&] { return source.downloaded == 8; });
  check (source.entered.try_acquire_for (2s));
  const auto jobs = d.jobs ().entries ();
  check (!jobs.empty () && jobs.back ().kind == job_kind::import);
  d.jobs ().cancel (jobs.back ().id);
  source.proceed.release ();
  wait ([&] { return posted (d, "1/2 imported - camera import canceled"); });
  check (source.downloaded == 8 && !source.clicks);
  auto ids = source_versions (d.store (), swatch (71).id ());
  check (ids.size () == 1
         && pinned_source::read (*version_location (d.store (), ids.front ()))
                == swatch (71));

  dialog = _open (root);
  check (_chosen (_list (dialog))
         == std::vector<std::string>{ "/D/alone.jpg" });
  source.image = [] (const auto &, bool) { return swatch (72); };
  source.block_file = true;
  click (dialog, title);
  wait ([&] { return source.downloaded == 9; });
  check (source.entered.try_acquire_for (2s));
  const auto active = d.jobs ().entries ();
  check (active.size () == 1 && active.front ().kind == job_kind::import);
  d.jobs ().cancel (active.front ().id);
  source.proceed.release ();
  wait (
      [&]
        {
          return d.messages ().history ().back ().text.starts_with (
              "1/1 imported to ");
        });
  const auto last = source_versions (d.store (), swatch (72).id ()).at (0);
  const auto saved = version_location (d.store (), last).value ();
  const auto &message = d.messages ().history ().back ();
  check (message.level == severity::note
         && message.text == "1/1 imported to " + saved.filename ().string ());
  check (pinned_source::read (saved) == swatch (72));
}

void
_remount (desk &d, camera::test::state &source)
{
  auto *root = GTK_WIDGET (d.window ());
  _press (root, "unmount camera");
  wait ([&] { return source.closed == 1; });
  d.settings ().set (ingest::folder, std::string ("$(EXIF.MODEL)/$(JOBCODE)"));
  _press (root, "mount camera");
  wait ([&] { return posted (d, "set a valid capture destination"); });
  check (button (root, title)
         && !gtk_widget_is_sensitive (button (root, "tethered shoot")));
  send ("windowfocus --sync key t");
  auto *dialog = _open (root);
  check (d.view () == "lighttable" && !source.clicks
         && source.downloaded == 9);
  auto *pattern = _field (dialog, "filmroll name");
  check (std::string_view (gtk_editable_get_text (pattern))
         == "$(EXIF.MODEL)/$(JOBCODE)");
  gtk_editable_set_text (pattern, "$(JOBCODE)");
  source.image = [] (const auto &, bool) { return swatch (73); };
  click (dialog, title);
  wait ([&] { return source.downloaded == 10 && !d.busy (); });
  check (source_versions (d.store (), swatch (73).id ()).size () == 1);
  _press (root, "unmount camera");
  wait ([&] { return source.closed == 2; });
  _press (root, "mount camera");
  _press (root, "tethered shoot");
  wait ([&] { return d.view () == "tethering" && !d.busy (); });
  check (d.panels ().reveal ("session"));
  auto *code = _field (d.panels ().widget ("session"), "jobcode");
  check (std::string_view (gtk_editable_get_text (code)) == "studio"
         && !source.clicks);
  check (d.show ("lighttable"));
}
}

int
main ()
{
  profile paths;
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.card_import", G_APPLICATION_NON_UNIQUE);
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
  settings.set (ingest::folder, std::string ("$(JOBCODE)"));
  settings.set_text ("plugins/session", "jobcode", "studio");
  {
    desk d (app, { paths.database, settings, parts });
    wait ([&] { return !d.busy (); });
    check (d.panels ().reveal ("import"));
    auto *root = GTK_WIDGET (d.window ());
    _press (root, "detect cameras");
    _press (root, "mount camera");
    wait ([&] { return button (root, title); });
    _queued (d, *source);
    source->files.at (1).modified = 117;
    settings.set (ingest::keep_name, true);
    settings.set_text ("ui_last", "import_jobcode", "river");
    auto *dialog = _open (root);
    check (!source->downloaded);
    auto *selected = _list (dialog);
    gtk_selection_model_select_item (selected, 1, true);
    settings.set_text ("ui_last", "import_initial_rating", "4");
    settings.set_text ("ui_last", "import_apply_metadata", "1");
    settings.set_text ("ui_last", "import_last_tags", "studio|table");
    settings.set_text (
        "ui_last", "import_fields",
        "{'creator':'Alex','title':'other.ppm-1970:01:01 00:01:58'}");
    source->block_file = true;
    click (dialog, title);
    wait ([] { return !window (title); });
    wait ([&] { return source->downloaded == 1; });
    check (source->entered.try_acquire_for (2s));
    settings.set_text ("ui_last", "import_initial_rating", "2");
    settings.set_text ("ui_last", "import_jobcode", "next");
    settings.set_text ("ui_last", "import_fields", "{'creator':'Sam'}");
    source->proceed.release ();
    wait ([&] { return d.browse ().size () == 1; });
    const auto ids
        = source_versions (d.store (), camera::test::swatch (180).id ());
    check (ids.size () == 1);
    const auto path = paths.output / "river/other.ppm";
    check (version_location (d.store (), ids.front ()) == path);
    check (pinned_source::read (path) == camera::test::swatch (180));
    const auto facts = read_facts (d.store (), ids.front ());
    check (facts.rating == 4 && facts.tags.contains ("studio|table"));
    check (facts.metadata.at ("creator") == "Alex"
           && facts.metadata.at ("jobcode") == "river"
           && !facts.metadata.contains ("preserved_filename"));
    check (source->downloaded == 1 && !source->clicks);
    _sorted (d, *source, paths.output);
    _cancel (d, *source);
    _remount (d, *source);
    check (settings.text ("plugins/session", "jobcode") == "studio");
  }

  desk reopened (app, { paths.database, settings, parts });
  wait ([&] { return !reopened.busy (); });
  check (reopened.panels ().reveal ("import"));
  auto *root = GTK_WIDGET (reopened.window ());
  _press (root, "detect cameras");
  _press (root, "mount camera");
  auto *dialog = _open (root);
  check (_chosen (_list (dialog)) == std::vector<std::string>{ "/D/alone.jpg" }
         && source->downloaded == 10);
  click (dialog, "select all");
  check (_chosen (_list (dialog)).size () == 6);
  click (dialog, "select new");
  check (_chosen (_list (dialog)) == std::vector<std::string>{ "/D/alone.jpg" }
         && source->downloaded == 10);
  gtk_selection_model_select_item (_list (dialog), 0, true);
  source->image = [] (const auto &, bool) { return swatch (31); };
  click (dialog, title);
  wait (
      [&]
        {
          return posted (reopened,
                         "0/1 imported - file already imported or skipped");
        });
  check (source_versions (reopened.store (), swatch (31).id ()).size () == 1);
  dialog = _open (root);
  click (dialog, title);
  const auto jobs = reopened.jobs ().entries ();
  check (!jobs.empty () && jobs.back ().queued);
  bool closed = false;
  reopened.leave ([&] { closed = true; });
  wait ([&] { return closed; });
  check (source->downloaded == 11 && source->closed == 4);
}
