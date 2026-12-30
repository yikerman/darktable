/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/atrous/settings.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/desktop/theme.h"
#include "ui/gui/workspace.hpp"
#include "ui/views/darkroom.hpp"

#include <cmath>
#include <format>
#include <source_location>
#include <stdexcept>

using namespace dt;

namespace
{
void
_wait (auto ready,
       std::source_location caller = std::source_location::current ())
{
  const auto deadline = g_get_monotonic_time () + 3 * G_TIME_SPAN_SECOND;
  while (g_get_monotonic_time () < deadline)
    {
      while (g_main_context_iteration (nullptr, false))
        {
        }
      if (ready ())
        return;
      g_usleep (1000);
    }
  throw std::runtime_error (
      std::format ("timed out at line {}", caller.line ()));
}

void
_input (const std::string &command)
{
  int status;
  if (!g_spawn_command_line_sync (("xdotool " + command).c_str (), nullptr,
                                  nullptr, &status, nullptr)
      || status)
    throw std::runtime_error (command);
}
}

int
main ()
{
  cases::profile paths;
  g_log_set_writer_func (cases::popup_log, nullptr, nullptr);
  auto *app = gtk_application_new ("org.darktable.test.atrous",
                                   G_APPLICATION_NON_UNIQUE);
  if (!g_application_register (G_APPLICATION (app), nullptr, nullptr)
      || !apply_theme (gdk_display_get_default (),
                       { .colors = palette::dark, .icons = true })
              .empty ())
    return 1;
  catalog_store store (paths.database);
  edit_events events;
  work_queue workers (2);
  const auto path = paths.output / "chart.tif";
  cases::write_chart (path);
  const auto version = import_source (store, events, path);
  auto *host = open_window (app, "dt-atrous");
  {
    darkroom room (app, store, events, workers, host);
    if (!room.open (version))
      return 2;
    _wait ([&] { return !room.busy (); });
    if (!room.add_operation ("atrous"))
      return 3;
    auto &editor = room.current ()->document.editor;
    const auto id = editor.current ()->stack.back ().id;
    const auto settings = [&]
      {
        return find_instance (*editor.current (), id)
            ->params.as<ops::atrous_settings> ();
      };
    auto *panels = room.panels ();
    if (!panels->focus (id) || panels->focused () != id)
      return 4;
    auto *mix = panels->control (id);
    auto *graph = gtk_widget_get_prev_sibling (mix);
    if (!graph || !gtk_widget_get_focusable (graph))
      return 5;
    auto *tabs = GTK_NOTEBOOK (gtk_widget_get_prev_sibling (graph));
    if (gtk_notebook_get_n_pages (tabs) != 3)
      return 6;
    gtk_test_accessible_assert_property (GTK_ACCESSIBLE (graph),
                                         GTK_ACCESSIBLE_PROPERTY_LABEL,
                                         "contrast equalizer graph");
    auto *spin = bauhaus::entry (mix);
    if (gtk_spin_button_get_value (spin) != 1)
      return 7;
    gtk_spin_button_set_value (spin, -.5);
    const auto original = settings ();
    if (original.mix != -.5f)
      return 8;
    gtk_window_present (host);
    gtk_test_widget_wait_for_draw (graph);
    _input ("search --onlyvisible --name ^dt-atrous$ windowfocus --sync");
    const auto move = [&] (int x, int y)
      {
        graphene_point_t from{ float (x), float (y) }, to{};
        if (!gtk_widget_compute_point (graph, GTK_WIDGET (host), &from, &to))
          throw std::runtime_error ("graph is outside the window");
        const int scale = gtk_widget_get_scale_factor (graph);
        _input (std::format ("search --onlyvisible --name ^dt-atrous$ "
                             "mousemove --window %@ {} {}",
                             std::lround (to.x * scale),
                             std::lround (to.y * scale)));
      };
    const int x = gtk_widget_get_width (graph) * 2 / 5;
    move (x, 95);
    _input ("mousedown 1");
    _wait ([&] { return editor.dragging ().has_value (); });
    if (!gtk_widget_has_focus (graph))
      return 9;
    move (x, 145);
    _wait ([&] { return settings ().luma.y[2] < .3f; });
    gtk_notebook_set_current_page (tabs, 1);
    gtk_drawing_area_set_content_height (GTK_DRAWING_AREA (graph), 150);
    _wait ([&] { return gtk_widget_get_height (graph) == 150; });
    move (x, 38);
    _wait ([&] { return settings ().chroma.y[2] > .7f; });
    _input ("mouseup 1");
    _wait ([&] { return !editor.dragging (); });
    const auto adjusted = settings ();
    if (adjusted.luma != original.luma
        || adjusted.chroma_noise != original.chroma_noise)
      return 10;
    room.history (false);
    if (settings () != original)
      return 11;
    room.history (true);
    if (settings () != adjusted)
      return 12;

    move (x, 125);
    _input ("mousedown 1");
    _wait ([&] { return editor.dragging ().has_value (); });
    move (x, 75);
    _wait ([&] { return settings ().chroma_noise.y[2] > .25f; });
    _input ("key Escape mouseup 1");
    _wait ([&] { return !editor.dragging (); });
    if (settings () != adjusted)
      return 13;
    move (x, 38);
    _input ("click --repeat 2 --delay 90 1");
    _wait ([&] { return settings () == original; });
    if (!panels->reset (id) || settings () != ops::atrous_settings{}
        || gtk_spin_button_get_value (spin) != 1)
      return 14;
    gtk_widget_grab_focus (graph);
    _input ("key Up");
    _wait ([&] { return settings ().chroma.y[2] > .509f; });
    _input ("key shift+Up");
    _wait ([&] { return settings ().chroma_noise.y[2] > .009f; });
    _input ("key Right");
    _wait ([&] { return settings ().chroma.x[2] > .403f; });
    if (settings ().chroma_noise.x != settings ().chroma.x)
      return 16;
    _input ("mousemove 20 20");
    gtk_test_widget_wait_for_draw (graph);
    auto *menu = panels->menu (id);
    _wait ([&] { return !panels->loading_recipe (); });
    auto *model = gtk_popover_menu_get_menu_model (GTK_POPOVER_MENU (menu));
    guint selected = 0;
    while (selected < guint (g_menu_model_get_n_items (model)))
      {
        g_autofree char *label = nullptr;
        if (g_menu_model_get_item_attribute (
                model, selected, G_MENU_ATTRIBUTE_LABEL, "s", &label)
            && std::string_view (label) == "clarity")
          break;
        ++selected;
      }
    if (selected == guint (g_menu_model_get_n_items (model))
        || !gtk_widget_activate_action (GTK_WIDGET (menu), "prompt.activate",
                                        "u", selected)
        || settings ().luma.y.front () != .6f
        || settings ().chroma.y.back () != .55f)
      return 15;
    const auto expected = editor.current ();
    _wait (
        [&]
          {
            return *document_session::open (store, version).editor.current ()
                   == *expected;
          });
  }
  {
    darkroom reopened (app, store, events, workers, host);
    if (!reopened.open (version))
      return 15;
    _wait ([&] { return !reopened.busy (); });
    const auto &item
        = reopened.current ()->document.editor.current ()->stack.back ();
    const auto &kept = item.params.as<ops::atrous_settings> ();
    if (kept.luma.y.front () != .6f || kept.edges.y.back () != 0
        || !reopened.panels ()->focus (item.id))
      return 17;
  }
  gtk_window_destroy (host);
  workers.drain ();
  g_object_unref (app);
}
