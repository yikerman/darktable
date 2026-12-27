/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/diffuse/settings.h"
#include "tests/unit/support/profile.h"
#include "ui/gtk_ffi.hpp"
#include "ui/libs/modulegroups.hpp"

#include <array>
#include <fstream>

using namespace dt;
using ops::diffuse_settings;

static void
_keys (const char *keys)
{
  const auto command = std::string ("xdotool search --onlyvisible --name "
                                    "^dt-diffuse$ windowfocus --sync key ")
                       + keys;
  int status;
  if (!g_spawn_command_line_sync (command.c_str (), nullptr, nullptr, &status,
                                  nullptr)
      || status)
    throw std::runtime_error ("cannot send slider input");
}

static bool
_wait (auto ready)
{
  const auto deadline = g_get_monotonic_time () + 3 * G_TIME_SPAN_SECOND;
  while (!ready () && g_get_monotonic_time () < deadline)
    {
      while (g_main_context_iteration (nullptr, false))
        {
        }
      g_usleep (1000);
    }
  return ready ();
}

int
main ()
{
  cases::profile paths;
  gtk_init ();
  catalog_store store (paths.database);
  edit_events events;
  const auto path = paths.output / "photo";
  std::ofstream (path) << "original";
  const auto version = import_source (store, events, path);
  auto image = std::make_shared<bound_image> (store, version, events);
  auto &editor = image->document.editor;
  auto &actions = image->actions;
  constexpr instance_id id{ 1 };
  if (actions.send (editor.id (), add_instance{ { id, diffuse_settings{} } })
      != action_result::changed)
    return 1;
  const auto read = [&]
    {
      return editor.current ()->stack.front ().params.as<diffuse_settings> ();
    };
  auto *host = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  auto *window = GTK_WINDOW (gtk_window_new ());
  gtk_window_set_title (window, "dt-diffuse");
  gtk_window_set_child (window, GTK_WIDGET (host));
  gtk::owned<GtkWidget> kept;
  {
    panel_stack panels (host, store, image, events, {}, 0, editor_panels (),
                        {});
    gtk_window_present (window);
    if (!panels.focus (id))
      return 2;
    auto *center = panels.field (id, "radius_center");
    auto *span = panels.field (id, "radius");
    auto *center_spin = bauhaus::entry (center);
    auto *span_spin = bauhaus::entry (span);
    for (const auto &[control, caption] :
         { std::pair{ center, "central radius" },
           std::pair{ span, "radius span" } })
      {
        gtk_test_accessible_assert_property (
            GTK_ACCESSIBLE (bauhaus::track (control)),
            GTK_ACCESSIBLE_PROPERTY_LABEL, caption);
        if (gtk_spin_button_get_digits (bauhaus::entry (control)))
          return 3;
      }
    if (gtk_adjustment_get_upper (gtk_spin_button_get_adjustment (center_spin))
            != 1024
        || gtk_adjustment_get_upper (
               gtk_spin_button_get_adjustment (span_spin))
               != 2048)
      return 4;

    const auto center_limits = bauhaus::visible_limits (center);
    const auto span_limits = bauhaus::visible_limits (span);
    if (center_limits.soft_min != 0 || center_limits.soft_max != 512
        || span_limits.soft_min != 1 || span_limits.soft_max != 512)
      return 4;

    gtk_spin_button_set_value (center_spin, 1024);
    gtk_spin_button_set_value (span_spin, 2048);
    const auto wide = editor.current ();
    if (read ().radius_center != 1024 || read ().radius != 2048)
      return 5;
    auto *track = bauhaus::track (center);
    gtk_widget_grab_focus (track);
    gtk_test_widget_wait_for_draw (track);
    _keys ("Return ctrl+a 0 Return");
    if (!_wait (
            [&] { return read ().radius_center == 0 && !editor.dragging (); })
        || read ().radius != 2048)
      return 6;
    gtk_widget_grab_focus (bauhaus::track (span));
    _keys ("Left");
    if (!_wait ([&] { return read ().radius == 2047 && !editor.dragging (); })
        || read ().radius_center != 0)
      return 7;

    if (actions.send (editor.id (), undo{}) != action_result::changed
        || actions.send (editor.id (), undo{}) != action_result::changed
        || editor.current () != wide)
      return 8;
    if (!panels.reset (id) || read ().radius_center != 0
        || read ().radius != 8)
      return 9;
    gtk_test_widget_wait_for_draw (span);
    auto *menu = panels.menu (id);
    if (!menu)
      return 10;
    auto *model = gtk_popover_menu_get_menu_model (GTK_POPOVER_MENU (menu));
    bool inpaint = false;
    for (int index = 0; index < g_menu_model_get_n_items (model); ++index)
      {
        g_autofree char *label = nullptr;
        if (g_menu_model_get_item_attribute (
                model, index, G_MENU_ATTRIBUTE_LABEL, "s", &label)
            && std::string_view (label) == "inpaint highlights")
          {
            inpaint = gtk_widget_activate_action (
                GTK_WIDGET (menu), "prompt.activate", "u", guint (index));
            break;
          }
      }
    if (!inpaint || read ().threshold != 1.41f)
      return 10;
    if (actions.send (editor.id (), undo{}) != action_result::changed
        || read ().threshold != 0
        || actions.send (editor.id (), redo{}) != action_result::changed
        || read ().threshold <= 0)
      return 11;
    kept = gtk::hold (span);
  }
  const auto before = editor.current ();
  gtk_spin_button_set_value (bauhaus::entry (kept.get ()), 500);
  gtk_window_destroy (window);
  if (editor.dragging () || editor.current () != before
      || !image->document.save (store, events))
    return 12;
  const auto reopened = document_session::open (store, version);
  if (*reopened.editor.current () != *before)
    return 13;
}
