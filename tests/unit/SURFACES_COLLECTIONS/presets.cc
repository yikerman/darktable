/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/library.h"
#include "session/prepare_import.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/RECIPES/menu.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/libs/collect.hpp"
#include "ui/libs/file_jobs.hpp"
#include <format>

using namespace dt;
using namespace dt::cases;

namespace
{
constexpr auto collection = "collections";
constexpr auto filtering = "collection filters";

void
_choose (desk &d, const char *panel, const char *label,
         std::source_location site = std::source_location::current ())
{
  auto *title = button (GTK_WIDGET (d.window ()), panel);
  check (title, site);
  auto *header = gtk_widget_get_parent (gtk_widget_get_parent (title));
  auto *more = gtk_widget_get_last_child (header);
  check (GTK_IS_BUTTON (more), site);
  g_signal_emit_by_name (more, "clicked");
  auto *menu = find (
      more, [] (GtkWidget *w)
        { return GTK_IS_POPOVER_MENU (w) && gtk_widget_get_mapped (w); });
  check (menu && activate_preset (GTK_POPOVER (menu), label), site);
}

void
_save (desk &d, const char *panel, const char *name)
{
  _choose (d, panel, "store new preset...");
  wait ([] { return window ("edit preset"); });
  auto *dialog = GTK_WIDGET (window ("edit preset"));
  auto *entry = find (dialog, [] (GtkWidget *w) { return GTK_IS_ENTRY (w); });
  check (entry);
  gtk_editable_set_text (GTK_EDITABLE (entry), name);
  click (dialog, "save");
  wait ([] { return !window ("edit preset"); });
}

GtkWidget *
_settings_dialog (desk &d)
{
  _choose (d, collection, "preferences...");
  wait ([] { return window ("collections settings"); });
  return GTK_WIDGET (window ("collections settings"));
}

GtkWidget *
_setting (GtkWidget *dialog, const char *label)
{
  auto *caption = find (
      dialog,
      [label] (GtkWidget *w)
        {
          return GTK_IS_LABEL (w)
                 && !g_strcmp0 (gtk_label_get_text (GTK_LABEL (w)), label);
        });
  check (caption);
  auto *control = gtk_label_get_mnemonic_widget (GTK_LABEL (caption));
  check (control);
  return control;
}

void
_save_settings (GtkWidget *dialog)
{
  click (dialog, "save");
  wait ([] { return !window ("collections settings"); });
}

void
_preferences (desk &d)
{
  auto *dialog = _settings_dialog (d);
  for (const auto *label : { "use single-click in the collections module",
                             "show image time with milliseconds" })
    {
      auto *control
          = find (dialog,
                  [label] (GtkWidget *w)
                    {
                      return GTK_IS_CHECK_BUTTON (w)
                             && !g_strcmp0 (gtk_check_button_get_label (
                                                GTK_CHECK_BUTTON (w)),
                                            label);
                    });
      check (control);
      gtk_check_button_set_active (GTK_CHECK_BUTTON (control), true);
    }
  _save_settings (dialog);
  check (d.settings ().text ("plugins/lighttable/collect", "single-click")
             == "1"
         && d.settings ().text ("lighttable/ui", "milliseconds") == "1");
}

void
_apply (desk &d, const browse_query &q)
{
  auto state = collections::session (d);
  state->apply (q);
  wait ([&] { return !state->loading; });
  check (d.browse ().filter () == q);
}

void
_activate (desk &d, const char *panel, const char *name)
{
  _choose (d, panel, name);
  auto state = collections::session (d);
  wait ([&] { return !state->loading; });
}
std::vector<std::string>
_rows (GtkWidget *panel)
{
  auto *list = find (panel, [] (GtkWidget *w) { return GTK_IS_LIST_BOX (w); });
  check (list);
  std::vector<std::string> labels;
  for (auto *row = gtk_widget_get_first_child (list); row;
       row = gtk_widget_get_next_sibling (row))
    {
      auto *label = gtk_widget_get_last_child (
          gtk_list_box_row_get_child (GTK_LIST_BOX_ROW (row)));
      check (GTK_IS_LABEL (label));
      labels.emplace_back (gtk_label_get_text (GTK_LABEL (label)));
    }
  return labels;
}

void
_facets (desk &d, const std::array<version_id, 2> &photos)
{
  check (d.panels ().reveal ("collect"));
  auto *panel = d.panels ().widget ("collect");
  const auto rows = [&] (const std::vector<std::string> &labels)
    { wait ([&] { return _rows (panel) == labels; }); };
  _apply (d, collections::defaults ());
  rows ({ "Beta (1)", "Zeta (1)" });
  auto *dialog = _settings_dialog (d);
  auto *sort = GTK_DROP_DOWN (_setting (dialog, "sort film rolls by"));
  gtk_drop_down_set_selected (sort, 1);
  _save_settings (dialog);
  rows ({ "Zeta (1)", "Beta (1)" });
  dialog = _settings_dialog (d);
  sort = GTK_DROP_DOWN (_setting (dialog, "sort film rolls by"));
  gtk_drop_down_set_selected (sort, 2);
  _save_settings (dialog);
  rows ({ "Beta (1)", "Zeta (1)" });
  dialog = _settings_dialog (d);
  gtk_spin_button_set_value (
      GTK_SPIN_BUTTON (
          _setting (dialog, "number of folder levels to show in lists")),
      2);
  _save_settings (dialog);
  rows ({ "A/Zeta (1)", "Z/Beta (1)" });

  change_facts (d.store (), d.events (), std::array{ photos[0] },
                { .tags = { { "Loose", true }, { "Trips|Boat", true } } });
  change_facts (d.store (), d.events (), std::array{ photos[1] },
                { .tags = { { "loose", true }, { "trips|boat", true } } });
  auto q = collections::defaults ();
  q.rules = { { collection_test{ collection_property::tag } } };
  _apply (d, q);
  rows ({ "uncategorized", "loose (2)", "trips (2)", "boat (2)" });
  dialog = _settings_dialog (d);
  auto *case_mode = GTK_DROP_DOWN (_setting (dialog, "tags case sensitivity"));
  gtk_drop_down_set_selected (case_mode, 1);
  auto *hide
      = find (dialog,
              [] (GtkWidget *w)
                {
                  return GTK_IS_CHECK_BUTTON (w)
                         && !g_strcmp0 (
                             gtk_check_button_get_label (GTK_CHECK_BUTTON (w)),
                             "do not set the 'uncategorized' entry for tags");
                });
  check (hide);
  gtk_check_button_set_active (GTK_CHECK_BUTTON (hide), true);
  _save_settings (dialog);
  rows ({ "Loose (1)", "Trips (1)", "Boat (1)", "loose (1)", "trips (1)",
          "boat (1)" });
  auto *entry = find (panel, [] (GtkWidget *w) { return GTK_IS_ENTRY (w); });
  check (entry);
  gtk_editable_set_text (GTK_EDITABLE (entry), "LOOSE");
  g_signal_emit_by_name (entry, "activate");
  wait ([&] { return !collections::session (d)->loading; });
  check (d.browse ().size () == 0);
  dialog = _settings_dialog (d);
  case_mode = GTK_DROP_DOWN (_setting (dialog, "tags case sensitivity"));
  gtk_drop_down_set_selected (case_mode, 0);
  _save_settings (dialog);
  wait ([&] { return d.browse ().size () == 2; });
}

void
_depth (desk &d, int value)
{
  auto *dialog = _settings_dialog (d);
  auto *depth = _setting (dialog, "number of collections to be stored");
  gtk_spin_button_set_value (GTK_SPIN_BUTTON (depth), value);
  _save_settings (dialog);
}

std::vector<browse_query>
_recent (desk &d)
{
  std::vector<browse_query> result;
  for (const auto &visit : d.browse ().history ())
    result.push_back (visit.query);
  return result;
}

std::vector<browse_query>
_history (desk &d)
{
  std::vector<browse_query> queries;
  for (int i = 0; i < 52; ++i)
    {
      auto q = collections::defaults ();
      q.rules = { { parse_rule (collection_property::filename,
                                std::format ("search-{}", i)) } };
      queries.push_back (q);
    }
  for (int i = 0; i <= 10; ++i)
    _apply (d, queries.at (i));
  check (_recent (d) == std::vector (queries.rend () - 10, queries.rend ()));

  _depth (d, 50);
  for (std::size_t i = 11; i < queries.size (); ++i)
    _apply (d, queries.at (i));
  check (_recent (d)
         == std::vector (queries.rbegin () + 1, queries.rend () - 1));

  _depth (d, 3);
  const std::vector kept (queries.rbegin () + 1, queries.rbegin () + 4);
  check (_recent (d) == kept);
  _depth (d, 50);
  check (_recent (d) == kept);
  d.settings ().save ();
  return kept;
}
}

int
main ()
{
  cases::profile paths;
  g_log_set_writer_func (popup_log, nullptr, nullptr);
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.surfacescollections", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));

  using enum collection_property;
  const auto all = collections::defaults ();
  auto one = all;
  one.rules = { { parse_rule (filename, "a.tif") } };
  auto pinned = all;
  pinned.filters
      = { { parse_rule (aspect_ratio, "<1"), rule_join::intersect, false,
            true },
          { parse_rule (rating_range, "5"), rule_join::unite, true } };
  pinned.sort = browse_sort::rating;
  pinned.descending = true;
  pinned.then = { { browse_sort::filename } };
  pinned.previous = sort_key{ browse_sort::id };
  {
    cases::desktop d (app, paths.database);
    const auto a = paths.output / "a.tif", b = paths.output / "b.tif";
    write_chart (a, 1);
    write_chart (b, 2);
    import_files (d, { a, b });
    wait ([&] { return !d.busy () && d.browse ().size () == 2; });
    check (!d.panels ().widget ("collect")
           && !d.panels ().widget ("filtering"));
    _preferences (d);
    _apply (d, one);
    _save (d, collection, "mine");
    check (d.browse ().size () == 1);
    _apply (d, pinned);
    _save (d, filtering, "mine");
    check (saved_settings (d.store (), "collections").contains ("mine")
           && saved_settings (d.store (), "filtering").contains ("mine"));

    _activate (d, filtering, "landscape");
    auto expected = pinned;
    expected.filters = { { parse_rule (aspect_ratio, ">=1.01"),
                           rule_join::intersect, false, true } };
    check (d.browse ().filter () == expected);

    _activate (d, filtering, "imported: last 24h");
    expected.filters
        = { { collection_test{ aspect_ratio }, rule_join::intersect, false,
              true },
            { parse_rule (imported, "[-0000:00:01 00:00:00;now]") } };
    expected.sort = browse_sort::imported;
    expected.descending = false;
    expected.then.clear ();
    expected.previous.reset ();
    check (d.browse ().filter () == expected);

    _activate (d, filtering, "initial setting");
    expected.filters
        = { { collection_test{ rating_range }, rule_join::intersect, false,
              true },
            { collection_test{ color }, rule_join::intersect, false, true },
            { collection_test{ search }, rule_join::intersect, false, true } };
    expected.sort = browse_sort::capture_time;
    check (d.browse ().filter () == expected);

    auto rated = all;
    rated.rules = { { parse_rule (rating, "4") } };
    _apply (d, rated);
    _save (d, collection, "rated");
    _apply (d, pinned);
    _activate (d, collection, "rated");
    expected = pinned;
    expected.rules = rated.rules;
    expected.filters[0].condition = collection_test{ aspect_ratio };
    expected.filters[1].condition = collection_test{ rating_range };
    check (d.browse ().filter () == expected);

    auto legacy = one;
    legacy.sort = browse_sort::title;
    save_setting (d.store (), "collections", "legacy",
                  encode_collection (legacy));
    _activate (d, collection, "legacy");
    check (d.browse ().filter () == legacy);
    _choose (d, collection, "edit this preset...");
    wait ([] { return window ("edit preset"); });
    click (GTK_WIDGET (window ("edit preset")), "cancel");
    _apply (d, all);
  }
  {
    cases::desktop d (app, paths.database);
    wait ([&] { return d.browse ().size () == 2; });
    _activate (d, collection, "mine");
    check (d.browse ().filter () == one && d.browse ().size () == 1);
    _activate (d, filtering, "mine");
    pinned.rules = one.rules;
    check (d.browse ().filter () == pinned);
    _activate (d, collection, "reset");
    pinned.rules = all.rules;
    check (d.browse ().filter () == pinned);
  }
  {
    cases::desktop d (app, paths.output / "other.db");
    check (saved_settings (d.store (), "collections").empty ()
           && saved_settings (d.store (), "filtering").empty ());
  }
  const auto preferences = paths.output / "preferences.db";
  std::vector<browse_query> kept;
  {
    cases::desktop d (app, preferences);
    const auto rolls = paths.output / "rolls";
    const auto a = rolls / "Z" / "Beta" / "a.tif";
    const auto b = rolls / "A" / "Zeta" / "b.tif";
    std::filesystem::create_directories (a.parent_path ());
    std::filesystem::create_directories (b.parent_path ());
    write_chart (a, 1);
    write_chart (b, 2);
    const auto ids
        = import_photos (d.store (), d.events (),
                         std::array{ prepare_import (a), prepare_import (b) });
    wait ([&] { return !d.busy () && d.browse ().size () == 2; });
    _facets (d, { ids[0], ids[1] });
    kept = _history (d);
  }
  {
    cases::desktop d (app, preferences);
    check (_recent (d) == kept);
    check (d.settings ().get (collections::history_depth) == 50);
  }
}
