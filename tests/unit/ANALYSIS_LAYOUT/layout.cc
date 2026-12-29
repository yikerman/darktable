/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/toneequal/panel.hpp"
#include "session/prepare_import.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"

#include <format>
#include <optional>
#include <string_view>

using namespace dt;
using namespace dt::cases;

constexpr int stock = 289, narrow = 220, wide = 380;

static graphene_rect_t
_bounds (GtkWidget *w)
{
  graphene_rect_t box;
  check (gtk_widget_compute_bounds (w, GTK_WIDGET (gtk_widget_get_root (w)),
                                    &box));
  return box;
}

static void
_press (GtkWidget *w, int button = 1)
{
  const auto box = _bounds (w);
  const auto x = box.origin.x + .5 * box.size.width;
  const auto y = box.origin.y + .5 * box.size.height;
  auto *hit = gtk_widget_pick (GTK_WIDGET (gtk_widget_get_root (w)), x, y,
                               GTK_PICK_DEFAULT);
  check (hit && (hit == w || gtk_widget_is_ancestor (hit, w)));
  const int scale = gtk_widget_get_scale_factor (w);
  send (std::format ("mousemove --window %1 {} {} click {}", int (x * scale),
                     int (y * scale), button));
}

static GtkWidget *
_button (GtkWidget *root, const char *tooltip)
{
  auto *result = find (
      root,
      [tooltip] (GtkWidget *w)
        {
          return GTK_IS_BUTTON (w)
                 && !g_strcmp0 (gtk_widget_get_tooltip_text (w), tooltip);
        });
  check (result);
  return result;
}

static void
_menu (GtkWidget *menu)
{
  const auto popup = [&]
    {
      return find (
          menu, [] (GtkWidget *w)
            { return GTK_IS_POPOVER_MENU (w) && gtk_widget_get_mapped (w); });
    };
  _press (menu);
  wait (popup);
  send ("key Escape");
  wait ([&] { return !popup (); });
}

static void
_check_panels (desktop &d, int width)
{
  auto &room = *d.editor ();
  auto &panels = *room.panels ();
  auto &editor = room.current ()->document.editor;
  const auto initial = editor.current ();
  const auto count = editor.revisions ().size ();
  auto *bar = d.panels ().widget ("modulegroups");
  auto *entry
      = find (bar, [] (GtkWidget *w) { return GTK_IS_SEARCH_ENTRY (w); });
  check (entry);
  auto *side
      = find (GTK_WIDGET (d.window ()), [] (GtkWidget *w)
                { return !g_strcmp0 (gtk_widget_get_name (w), "right"); });
  check (side && gtk_widget_get_width (side) == width);
  std::optional<float> menu_x;
  for (auto [name, pages] : { std::pair{ "exposure", 0 },
                              { "color calibration", 7 },
                              { "tone equalizer", 3 } })
    {
      if (!pages && width != stock)
        continue;
      gtk_editable_set_text (GTK_EDITABLE (entry), name);
      g_signal_emit_by_name (entry, "activate");
      const auto id = panels.focused ().value ();
      check (panels.expanded (id));
      auto *module = panels.control (id);
      while (module && !gtk_widget_has_css_class (module, "module"))
        module = gtk_widget_get_parent (module);
      check (module);
      gtk_test_widget_wait_for_draw (module);
      auto *scroller = GTK_SCROLLED_WINDOW (
          gtk_widget_get_ancestor (module, GTK_TYPE_SCROLLED_WINDOW));
      auto *horizontal = gtk_scrolled_window_get_hadjustment (scroller);
      const auto fits = [&]
        {
          return gtk_adjustment_get_upper (horizontal)
                     == gtk_adjustment_get_page_size (horizontal)
                 && gtk_widget_get_width (side) == width;
        };
      check (fits ());
      auto *menu = _button (gtk_widget_get_first_child (module), "presets");
      const auto x = _bounds (menu).origin.x;
      check (!menu_x || x == *menu_x);
      menu_x = x;
      _menu (menu);
      if (!pages)
        continue;
      auto *tabs = GTK_NOTEBOOK (
          find (module, [] (GtkWidget *w) { return GTK_IS_NOTEBOOK (w); }));
      check (tabs && gtk_notebook_get_n_pages (tabs) == pages);
      for (int page = pages - 1; page >= 0; --page)
        {
          auto *tab = gtk_notebook_get_tab_label (
              tabs, gtk_notebook_get_nth_page (tabs, page));
          if (width == wide)
            check (!pango_layout_is_ellipsized (
                gtk_label_get_layout (GTK_LABEL (tab))));
          _press (tab);
          wait ([&] { return gtk_notebook_get_current_page (tabs) == page; });
          gtk_test_widget_wait_for_draw (tab);
          check (fits ());
        }
      const bool tone = std::string_view (name) == "tone equalizer";
      auto *slider = panels.field (id, tone ? "noise" : "gamut");
      auto *spin = GTK_WIDGET (bauhaus::entry (slider));
      _press (bauhaus::track (slider), 3);
      wait ([&] { return gtk_widget_get_mapped (spin); });
      send ("key Right Escape");
      wait (
          [&]
            { return !gtk_widget_get_mapped (spin) && !editor.dragging (); });
      check (editor.current () == initial
             && editor.revisions ().size () == count);
      if (!tone)
        {
          auto *mapping = GTK_EXPANDER (
              find (module,
                    [] (GtkWidget *w)
                      {
                        return GTK_IS_EXPANDER (w)
                               && !g_strcmp0 (
                                   gtk_expander_get_label (GTK_EXPANDER (w)),
                                   "area color mapping");
                      }));
          check (mapping);
          for (bool expanded : { true, false })
            {
              _press (gtk_expander_get_label_widget (mapping));
              wait (
                  [&]
                    {
                      return bool (gtk_expander_get_expanded (mapping))
                             == expanded;
                    });
              gtk_test_widget_wait_for_draw (GTK_WIDGET (mapping));
              check (fits ());
            }
          continue;
        }
      auto *mask = _button (module, "display exposure mask");
      const auto box = _bounds (mask);
      const auto bottom = _bounds (GTK_WIDGET (scroller));
      check (box.origin.y + box.size.height
             <= bottom.origin.y + bottom.size.height);
      _press (mask);
      wait (
          [&]
            {
              render_options opts;
              adjust_view (room.canvas (), opts);
              return opts.view
                     == view_of<ops::toneequal_settings> (
                         id, ops::toneequal_view{ true });
            });
      check (editor.revisions ().size () == count + 1);
      check (d.run ("undo") && editor.current () == initial);
    }
}

int
main ()
{
  profile paths;
  g_set_prgname ("darktable");
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.analysislayout", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  g_log_set_writer_func (popup_log, nullptr, nullptr);
  g_object_set (gtk_settings_get_default (), "gtk-enable-animations", false,
                "gtk-font-name", "Noto Sans 10", nullptr);
  desktop d (app, paths.database);
  const auto file = paths.output / "chart.tif";
  write_chart (file);
  const auto photo = import_photos (d.store (), d.events (),
                                    std::array{ prepare_import (file) })
                         .front ();
  wait ([&] { return !d.busy () && d.browse ().size () == 1; });
  auto *root = GTK_WIDGET (d.window ());
  const int scale = gtk_widget_get_scale_factor (root);
  send (std::format ("windowfocus --sync windowsize %1 {} {}", 1440 * scale,
                     960 * scale));
  wait (
      [&]
        {
          return gtk_widget_get_height (root) == 960
                 && gtk_widget_get_width (root) == 1440;
        });
  for (int width : { stock, narrow, wide })
    {
      if (width != stock)
        d.settings ().set_text ("layout/darkroom", "right_width",
                                std::to_string (width));
      check (d.open (photo));
      wait (
          [&]
            { return d.editor () && d.editor ()->current () && !d.busy (); });
      gtk_test_widget_wait_for_draw (root);
      _check_panels (d, width);
      check (d.show ("lighttable"));
      wait ([&] { return !d.editor () && !d.busy (); });
      check (d.settings ().text ("layout/darkroom", "right_width")
             == std::to_string (width));
    }
}
