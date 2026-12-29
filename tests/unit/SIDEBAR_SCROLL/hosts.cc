/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/exposure/settings.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/bauhaus/controls.h"
#include "ui/masks/options.hpp"

#include <array>
#include <cmath>
#include <format>

using namespace dt;
using namespace dt::cases;

namespace
{
constexpr const char *plain = "click 5";
constexpr const char *chord_wheel
    = "keydown Control_L Alt_L click 5 keyup Alt_L Control_L";

GtkWidget *
named (GtkWidget *root, const char *name)
{
  return find (root,
               [name] (GtkWidget *w)
                 {
                   return gtk_widget_get_mapped (w)
                          && !g_strcmp0 (gtk_widget_get_name (w), name);
                 });
}

GtkScrolledWindow *
scroller (GtkWidget *root)
{
  check (root != nullptr);
  auto *scroll = find (
      root, [] (GtkWidget *w)
        { return GTK_IS_SCROLLED_WINDOW (w) && gtk_widget_get_mapped (w); });
  check (scroll != nullptr);
  return GTK_SCROLLED_WINDOW (scroll);
}

void
wheel (GtkWidget *window, GtkWidget *target, const char *steps)
{
  gtk_test_widget_wait_for_draw (target);
  graphene_rect_t rect;
  check (gtk_widget_compute_bounds (target, window, &rect));
  const auto x = rect.origin.x + rect.size.width / 2;
  const auto y = rect.origin.y + rect.size.height / 2;
  auto *hit = gtk_widget_pick (window, x, y, GTK_PICK_DEFAULT);
  check (hit && (hit == target || gtk_widget_is_ancestor (hit, target)));
  const auto scale = gtk_widget_get_scale_factor (target);
  send (std::format ("windowfocus --sync mousemove --window %1 {} {} {}",
                     int (scale * x), int (scale * y), steps));
  gtk_test_widget_wait_for_draw (target);
}
}

int
main ()
{
  profile paths;
  g_set_prgname ("darktable");
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.sidebarwheel", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  g_log_set_writer_func (popup_log, nullptr, nullptr);
  g_object_set (gtk_settings_get_default (), "gtk-enable-animations", false,
                nullptr);

  const auto config = paths.home / "desktop.ini";
  {
    settings_store settings (config);
    settings.set (masks::position, int (masks::placement::canvas));
    settings.set (masks::always, true);
    settings.set (masks::folded, false);
    settings.set (masks::forget_opacity, true);
    settings.save ();
  }
  const auto file = paths.output / "sample.tif";
  write_chart (file);
  constexpr instance_id exposure{ 4 };
  constexpr instance_id balance{ 8 };
  version_id id;
  {
    catalog_store store (paths.database);
    edit_events events;
    id = import_source (store, events, file);
    auto saved = document_session::open (store, id);
    auto image = *saved.editor.current ();
    image.stack = { { exposure, exposure_settings{} },
                    { balance, defaults ("colorbalancergb") } };
    saved.editor.apply (cases::valid (image));
    check (saved.save (store, events));
  }
  desktop d (app, paths.database, config,
             [] (settings_store &settings)
               {
                 settings.override ("layout/maximized=0");
                 settings.override ("layout/width=1100");
                 settings.override ("layout/height=590");
               });
  auto *window = GTK_WIDGET (d.window ());
  wait ([&] { return !d.busy (); });
  check (d.open (id));
  wait ([&] { return !d.busy () && d.editor () && d.editor ()->current (); });
  auto &room = *d.editor ();
  auto &editor = room.current ()->document.editor;
  auto &panels = *room.panels ();
  check (panels.focus (exposure));

  wait ([&] { return named (window, "masks-split"); });
  auto *dock = named (window, "masks-split");
  check (dock && GTK_IS_PANED (dock));
  auto *split = GTK_PANED (dock);
  auto *left = scroller (named (window, "left"));
  auto *right = scroller (named (window, "right"));
  const std::array sidebars
      = { left, right, scroller (gtk_paned_get_start_child (split)),
          scroller (gtk_paned_get_end_child (split)) };
  const auto opacity = [&]
    { return d.settings ().text ("plugins/darkroom/masks", "opacity"); };
  const auto circle = [&]
    {
      auto *tool = named (dock, "mask-circle");
      check (tool != nullptr);
      g_signal_emit_by_name (tool, "clicked");
    };
  for (bool by_default : { false, true, false })
    {
      if (by_default)
        {
          circle ();
          wheel (window, room.canvas (),
                 "keydown Control_L click 5 keyup Control_L");
          check (!opacity ().empty ()
                 && std::abs (std::stod (opacity ()) - .95) < .001);
        }
      const auto before_opacity = opacity ();
      if (d.settings ().get (sidebar_scroll_default) != by_default)
        {
          check (d.run ("preferences"));
          wait ([] { return dt::cases::window ("preferences"); });
          auto *dialog = GTK_WIDGET (dt::cases::window ("preferences"));
          auto *toggle = GTK_CHECK_BUTTON (
              find (dialog,
                    [] (GtkWidget *w)
                      {
                        return GTK_IS_CHECK_BUTTON (w)
                               && !g_strcmp0 (gtk_check_button_get_label (
                                                  GTK_CHECK_BUTTON (w)),
                                              sidebar_scroll_default.label);
                      }));
          check (toggle
                 && bool (gtk_check_button_get_active (toggle)) != by_default);
          gtk_check_button_set_active (toggle, by_default);
          click (dialog, "apply");
          wait ([] { return !dt::cases::window ("preferences"); });
          check (settings_store (config).get (sidebar_scroll_default)
                 == by_default);
        }
      check (opacity () == before_opacity);
      if (by_default)
        circle ();
      for (auto *sidebar : sidebars)
        {
          auto *viewport
              = GTK_VIEWPORT (gtk_scrolled_window_get_child (sidebar));
          auto *content = GTK_BOX (gtk_viewport_get_child (viewport));
          auto *background = gtk_drawing_area_new ();
          // give all four assembled panes room to scroll at the same size
          gtk_widget_set_size_request (background, -1, 900);
          gtk_box_prepend (content, background);
          auto *position = gtk_scrolled_window_get_vadjustment (sidebar);
          gtk_test_widget_wait_for_draw (background);
          const auto page = gtk_adjustment_get_page_size (position);
          for (bool chord : { false, true })
            {
              gtk_adjustment_set_value (position, 0);
              gtk_test_widget_wait_for_draw (background);
              graphene_rect_t area;
              check (gtk_widget_compute_bounds (GTK_WIDGET (viewport), window,
                                                &area));
              const auto scale = gtk_widget_get_scale_factor (window);
              send (std::format (
                  "windowfocus --sync mousemove --window %1 {} {} {}",
                  int ((area.origin.x + 20) * scale),
                  int ((area.origin.y + 20) * scale),
                  chord ? chord_wheel : plain));
              gtk_test_widget_wait_for_draw (background);
              const auto movement
                  = by_default != chord ? std::pow (page, 2. / 3.) : 0.;
              check (std::abs (gtk_adjustment_get_value (position) - movement)
                     < 0.0001);
            }
          gtk_box_remove (content, background);
        }
      auto *track = bauhaus::track (panels.field (exposure, "ev"));
      check (track != nullptr);
      wait ([&] { return gtk_widget_get_mapped (track); });
      auto *position = gtk_scrolled_window_get_vadjustment (right);
      graphene_rect_t bounds;
      gtk_test_widget_wait_for_draw (track);
      check (gtk_widget_compute_bounds (track, GTK_WIDGET (right), &bounds));
      const auto top = gtk_adjustment_get_value (position) + bounds.origin.y;
      check (gtk_widget_grab_focus (track));
      gtk_adjustment_set_value (
          position,
          top
              + (bounds.size.height - gtk_adjustment_get_page_size (position))
                    / 2);
      gtk_test_widget_wait_for_draw (track);
      const auto before = editor.current ();
      const auto before_scroll = gtk_adjustment_get_value (position);
      wheel (window, track, by_default ? chord_wheel : plain);
      wait ([&] { return editor.current () != before; });
      if (gtk_adjustment_get_value (position) != before_scroll)
        g_error (
            "slider wheel with pref %d moved the sidebar from %.6f to %.6f",
            by_default, before_scroll, gtk_adjustment_get_value (position));
      check (editor.current ()->stack[0].params != before->stack[0].params);
      check (d.run ("undo") && editor.current () == before);
    }
  check (panels.focus (balance));
  auto *tabs = GTK_NOTEBOOK (
      find (GTK_WIDGET (right),
            [] (GtkWidget *w)
              {
                return GTK_IS_NOTEBOOK (w) && gtk_widget_get_mapped (w)
                       && gtk_widget_has_css_class (w, "operation-tabs");
              }));
  check (tabs != nullptr);
  auto *tab
      = gtk_notebook_get_tab_label (tabs, gtk_notebook_get_nth_page (tabs, 0));
  check (tab != nullptr);
  auto *position = gtk_scrolled_window_get_vadjustment (right);
  graphene_rect_t bounds;
  gtk_test_widget_wait_for_draw (tab);
  check (gtk_widget_compute_bounds (tab, GTK_WIDGET (right), &bounds));
  const auto top = gtk_adjustment_get_value (position) + bounds.origin.y;
  gtk_adjustment_set_value (
      position,
      top
          + (bounds.size.height - gtk_adjustment_get_page_size (position))
                / 2);
  gtk_test_widget_wait_for_draw (tab);
  const auto before_tab = editor.current ();
  const auto page = gtk_notebook_get_current_page (tabs);
  const auto before_scroll = gtk_adjustment_get_value (position);
  wheel (window, tab, plain);
  check (editor.current () == before_tab);
  if (gtk_adjustment_get_value (position) != before_scroll)
    g_error ("tab wheel moved the sidebar from %.6f to %.6f", before_scroll,
             gtk_adjustment_get_value (position));
  g_print ("plain tab wheel changed page: %s\n",
           gtk_notebook_get_current_page (tabs) != page ? "yes" : "no");
  check (room.save ());
  wait ([&] { return !d.busy (); });
}
