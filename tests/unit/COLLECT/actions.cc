/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/library.h"
#include "catalog/photo_groups.h"
#include "ops/exposure/settings.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/libs/collect.hpp"
#include "ui/libs/file_jobs.hpp"
#include "ui/views/preview.hpp"

#include <format>

using namespace dt;
using namespace dt::cases;

static void
_click (desk &d, version_id id, bool group, const std::string &gesture)
{
  auto *picture = d.table ()->picture (id);
  check (picture);
  auto *tile = gtk_widget_get_parent (GTK_WIDGET (picture));
  gtk_test_widget_wait_for_draw (tile);
  graphene_rect_t box;
  check (gtk_widget_compute_bounds (tile, GTK_WIDGET (d.window ()), &box));
  const auto scale = gtk_widget_get_scale_factor (tile);
  const auto x
      = group ? std::min (box.size.width, 252.f) - 6 : box.size.width * .4;
  // the rating strip can cross the center of a short comparison tile
  const auto y = group ? 6 : std::min (40.f, box.size.height * .25f);
  send (std::format ("mousemove --window %1 {} {} {}",
                     int ((box.origin.x + x) * scale),
                     int ((box.origin.y + y) * scale), gesture));
  run_for (.15);
}

int
main (int argc, char **argv)
{
  cases::profile paths;
  g_log_set_writer_func (cases::popup_log, nullptr, nullptr);
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.collect.actions", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  cases::desktop d (app, paths.database);
  d.settings ().set (prefer_hover, false);
  std::vector<std::filesystem::path> files;
  for (int i = 1; i <= 4; ++i)
    {
      files.push_back (paths.home / std::format ("{}.tif", i));
      write_chart (files.back (), i);
    }
  import_files (d, files);
  auto &b = d.browse ();
  auto service = collections::session (d);
  const auto settle
      = [&] { wait ([&] { return !d.busy () && !service->loading; }); };
  settle ();
  send ("windowfocus --sync mousemove 1220 940");
  const auto four = b.page (0, 4);
  const auto a = four.cell (0).id, second = four.cell (1).id,
             c = four.cell (2).id, last = four.cell (3).id;
  const auto cell
      = [&] (version_id id) { return browse_cell{ b.generation (), id }; };
  const std::string_view scenario = argc == 1 ? "pending" : argv[1];
  if (scenario == "pending" || scenario == "expand")
    {
      group_versions (d.store (), d.events (), std::array{ second, c });
      const auto original = collections::defaults ();
      auto next = original;
      next.rules = { { parse_rule (collection_property::filename, "1.tif"),
                       rule_join::exclude } };
      if (scenario == "pending")
        {
          service->apply (next, last);
          check (d.run ("collection/group"));
          check (d.run ("collection/hide_rejected"));
          settle ();
          next.group_sources = next.hide_rejected = true;
          check (b.filter () == next && b.anchor () == last);
          check (b.size () == 2 && !b.position (a));
          check (d.run ("collect/back"));
          settle ();
          check (b.filter () == original);
        }
      else
        {
          d.filter ({ .group_sources = true });
          check (b.focus (cell (second)));
          next.group_sources = true;
          service->apply (next, last);
          check (d.run ("collection/expand"));
          settle ();
          check (b.filter () == next && b.anchor () == last);
          check (b.size () == 3 && b.position (c) == 1);
        }
    }
  else if (scenario == "strip" || scenario == "marker")
    {
      group_versions (d.store (), d.events (), std::array{ a, second });
      d.filter ({ .group_sources = true });
      check (b.select (cell (a)));
      check (d.run ("culling"));
      settle ();
      auto *strip = d.panels ().widget ("filmstrip");
      const auto on_strip = [&] (version_id id)
        {
          return cases::find (strip,
                              [id] (GtkWidget *w)
                                {
                                  auto *marks
                                      = gtk::attached<thumbnail_overlay> (w);
                                  return marks && marks->row.id == id
                                         && gtk_widget_get_mapped (w);
                                });
        };
      wait ([&] { return on_strip (a); });
      check (!on_strip (second));
      if (scenario == "strip")
        check (d.run ("collection/expand"));
      else
        _click (d, a, true, "click 1");
      settle ();
      check (b.position (second) == 1);
      check (d.table ()->rows ()[1].id == second);
      check (on_strip (second));
      check (d.run ("collection/expand"));
      settle ();
      check (!b.position (second) && !on_strip (second));
    }
  else if (scenario == "editor" || scenario == "collapse")
    {
      group_versions (d.store (), d.events (), std::array{ second, c });
      d.filter ({ .group_sources = true });
      check (b.expand (cell (second), true));
      const auto active = scenario == "collapse" ? c : a;
      check (d.open (active));
      settle ();
      check (d.editor () && d.editor ()->current ());
      if (scenario == "collapse")
        {
          _click (d, second, true, "click 1");
          settle ();
          check (!b.position (c) && b.anchor () == second);
          check (b.edit_target () == c
                 && d.editor ()->current ()->document.version ().id == c);
          _click (d, second, true, "click 1");
          settle ();
          check (b.position (c) && b.anchor () == c);
        }
      else
        for (const auto *gesture : { "keydown Ctrl click 1 keyup Ctrl",
                                     "keydown Shift click 1 keyup Shift" })
          {
            b.clear_selection ();
            _click (d, second, true, gesture);
            settle ();
            check (b.selection () == std::set{ second, c });
            check (b.edit_target () == a
                   && d.editor ()->current ()->document.version ().id == a);
          }
    }
  else
    {
      const auto reveal = [&] (const char *name)
        {
          check (d.panels ().reveal (name));
          auto *panel = d.panels ().widget (name);
          wait ([&] { return gtk_widget_get_mapped (panel); });
          return panel;
        };
      const auto version_name = [] (GtkWidget *panel)
        {
          auto *field
              = cases::find (panel,
                             [] (GtkWidget *w)
                               {
                                 return GTK_IS_TEXT_VIEW (w)
                                        && !g_strcmp0 (gtk_widget_get_name (w),
                                                       "version_name");
                               });
          check (field);
          return field;
        };
      const auto tag = [&] (const char *value)
        {
          auto *panel = reveal ("tagging");
          auto *entry = cases::find (panel, [] (GtkWidget *w)
                                       { return GTK_IS_ENTRY (w); });
          check (entry && gtk_widget_is_sensitive (entry));
          gtk_editable_set_text (GTK_EDITABLE (entry), value);
          g_signal_emit_by_name (entry, "activate");
          settle ();
        };
      check (b.select (cell (a)));
      if (scenario == "blank")
        {
          auto *panel = reveal ("image");
          auto *field = version_name (reveal ("metadata"));
          check (gtk_widget_is_sensitive (field));
          settle ();
          graphene_rect_t box;
          auto *grid = d.table ()->widget ();
          check (gtk_widget_compute_bounds (grid, GTK_WIDGET (d.window ()),
                                            &box));
          const int scale = gtk_widget_get_scale_factor (grid);
          send (std::format (
              "mousemove --window %1 {} {} click 1",
              int ((box.origin.x + box.size.width * .5) * scale),
              int ((box.origin.y + box.size.height * .8) * scale)));
          wait ([&] { return b.selection ().empty (); });
          run_for (.12);
          check (d.targets ().versions.empty ());
          check (!gtk_widget_is_sensitive (button (panel, "remove")));
          check (!gtk_widget_is_sensitive (field));
          click (panel, "remove");
          check (!window ("remove image?") && !window ("remove images?")
                 && find_version (d.store (), a));
        }
      else if (scenario == "style")
        {
          edit fragment{};
          fragment.stack = { { instance_id{ 1 }, exposure_settings{ 1 } } };
          save_style (d.store (), "light", cases::fragment (fragment));
          auto *panel = reveal ("styles");
          auto *list = GTK_LIST_BOX (cases::find (
              panel, [] (GtkWidget *w) { return GTK_IS_LIST_BOX (w); }));
          wait ([&] { return gtk_list_box_get_row_at_index (list, 0); });
          gtk_list_box_select_row (list,
                                   gtk_list_box_get_row_at_index (list, 0));
          group_versions (d.store (), d.events (), std::array{ second, a });
          d.filter ({ .group_sources = true });
          check (b.select (cell (second)));
          check (b.select (cell (c), selection_mode::toggle));
          run_for (.1);
          check (d.targets ().versions == std::vector{ a, second, c });
          check (gtk_widget_is_sensitive (button (panel, "apply")));
          click (panel, "apply");
          settle ();
          for (const auto &row : four.rows)
            check ((row.head != find_version (d.store (), row.id)->head)
                   == (row.id == second || row.id == c));
        }
      else if (scenario == "representative")
        {
          group_versions (d.store (), d.events (), std::array{ second, a });
          d.filter ({ .group_sources = true });
          check (b.select (cell (second)));
          run_for (.1);
          check (!b.position (a) && b.position (second) == 0);
          check (d.targets ().versions == std::vector{ a, second });
          check (b.freeze (false, false).versions == std::vector{ second });
          auto *panel = reveal ("metadata");
          auto *field = version_name (panel);
          check (gtk_widget_is_sensitive (field));
          gtk_text_buffer_set_text (
              gtk_text_view_get_buffer (GTK_TEXT_VIEW (field)), "grouped", -1);
          click (panel, "apply");
          settle ();
          for (const auto id : { a, second, c, last })
            check (
                read_facts (d.store (), id).metadata.contains ("version_name")
                == (id == second || id == a));
          tag ("grouped");
          for (const auto id : { a, second, c, last })
            check (read_facts (d.store (), id).tags.contains ("grouped")
                   == (id == second || id == a));
          check (b.select (cell (c), selection_mode::toggle));
          check (!d.run ("image/metadata/copy"));
          check (d.run ("image/remove"));
          wait ([] { return window ("remove images?"); });
          check (b.select (cell (last)));
          click (GTK_WIDGET (window ("remove images?")), "yes");
          settle ();
          for (const auto id : { a, second, c, last })
            check (find_version (d.store (), id).has_value () == (id == last));
        }
      else
        {
          check (b.select (cell (last), selection_mode::extend));
          check (d.run ("culling/dynamic"));
          settle ();
          const auto rating = read_facts (d.store (), c).rating;
          _click (d, c, false, "click 1");
          check (d.targets ().versions == std::vector{ c });
          check (read_facts (d.store (), c).rating == rating);
          tag ("chosen");
          for (const auto id : { a, second, c, last })
            check (read_facts (d.store (), id).tags.contains ("chosen")
                   == (id == c));
        }
    }
}
