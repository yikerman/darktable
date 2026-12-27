/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/cacorrectrgb/settings.h"
#include "tests/unit/support/profile.h"
#include "ui/gtk_ffi.hpp"
#include "ui/panels/operation_gui.hpp"

#include <cmath>
#include <format>
#include <fstream>

using namespace dt;
using namespace dt::ops;

static GtkWidget *
_control (GtkWidget *parent, std::string_view key)
{
  for (auto *w = gtk_widget_get_first_child (parent); w;
       w = gtk_widget_get_next_sibling (w))
    if (const auto *address = gtk::attached<field_address> (w);
        address && address->key == key)
      return w;
  return nullptr;
}

static void
_gesture (GtkWidget *widget, std::string_view gesture)
{
  graphene_point_t pos{ 10, 10 }, local;
  if (!gtk_widget_compute_point (
          widget, GTK_WIDGET (gtk_widget_get_root (widget)), &pos, &local))
    g_error ("missing refinement control bounds");
  const int scale = gtk_widget_get_scale_factor (widget);
  const auto command = std::format (
      "xdotool search --onlyvisible --name ^dt-rgb-aberrations$ "
      "windowfocus --sync %1 mousemove --window %1 {} {} "
      "{}",
      std::lround (local.x * scale), std::lround (local.y * scale), gesture);
  int status;
  if (!g_spawn_command_line_sync (command.c_str (), nullptr, nullptr, &status,
                                  nullptr)
      || status)
    g_error ("failed to replay the refinement control");

  const auto deadline
      = g_get_monotonic_time () + 100 * G_TIME_SPAN_MILLISECOND;
  while (g_get_monotonic_time () < deadline)
    {
      while (g_main_context_iteration (nullptr, false))
        {
        }
      g_usleep (1000);
    }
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
  auto doc = document_session::open (store, version);
  auto &editor = doc.editor;
  edit_actions actions (editor, events);
  const instance_id id{ 1 };
  const auto &spec = operation (cacorrectrgb_settings::name);
  if (spec.version () != 1 || !spec.presets.empty ()
      || actions.send (editor.id (),
                       add_instance{ { id, cacorrectrgb_settings{} } })
             != action_result::changed)
    return 1;
  const auto values = [&]
    { return present (find_instance (*editor.current (), id)).params; };

  const panel_context context{ editor, actions, events, {}, 0 };
  const auto definition = std::ranges::find (
      editor_panels (), std::string_view (cacorrectrgb_settings::name),
      &panel_definition::name);
  if (definition == editor_panels ().end ())
    return 2;
  auto panel = definition->build (context, id);
  auto *window = GTK_WINDOW (gtk_window_new ());
  gtk_window_set_title (window, "dt-rgb-aberrations");
  gtk_window_set_default_size (window, 320, 240);
  gtk_window_set_child (window, panel.widget);
  gtk_window_present (window);
  auto refresh = events.subscribe (
      [&] (const edit_event &event)
        {
          if (const auto *change = std::get_if<live_edit> (&event))
            panel.refresh (present (find_instance (*change->root, id)));
        });
  auto *guide = GTK_DROP_DOWN (_control (panel.widget, "guide_channel"));
  auto *mode = GTK_DROP_DOWN (_control (panel.widget, "mode"));
  auto *radius = bauhaus::entry (_control (panel.widget, "radius"));
  auto *strength = bauhaus::entry (_control (panel.widget, "strength"));
  auto *refine = GTK_CHECK_BUTTON (gtk_widget_get_first_child (
      _control (panel.widget, "refine_manifolds")));
  if (!guide || !mode || !radius || !strength || !refine
      || gtk_drop_down_get_selected (guide) != 1
      || gtk_drop_down_get_selected (mode) != 0
      || gtk_spin_button_get_value (radius) != 5
      || gtk_spin_button_get_value (strength) != .5
      || gtk_check_button_get_active (refine)
      || !gtk_widget_grab_focus (GTK_WIDGET (refine)))
    return 3;

  gtk_drop_down_set_selected (guide, 2);
  gtk_drop_down_set_selected (mode, 1);
  gtk_spin_button_set_value (radius, 37);
  gtk_spin_button_set_value (strength, 2.25);
  auto before_iteration = editor.current ();
  gtk_check_button_set_active (refine, true);
  const cacorrectrgb_settings updated{ .guide_channel
                                       = cacorrectrgb_guide::blue,
                                       .radius = 37,
                                       .strength = 2.25f,
                                       .mode = cacorrectrgb_mode::darken,
                                       .refine_manifolds = true };
  if (values () != operation_values (updated) || !doc.save (store, events))
    return 4;
  auto reloaded = document_session::open (store, version);
  const panel_context loaded{ reloaded.editor, actions, events, {}, 0 };
  auto rebuilt = definition->build (loaded, id);
  const auto hold = gtk::hold (rebuilt.widget);
  auto *loaded_refine = GTK_CHECK_BUTTON (gtk_widget_get_first_child (
      _control (rebuilt.widget, "refine_manifolds")));
  if (!gtk_check_button_get_active (loaded_refine)
      || *reloaded.editor.current () != *editor.current ())
    return 5;
  rebuilt.unbind ();

  if (actions.send (editor.id (), undo{}) != action_result::changed
      || editor.current () != before_iteration
      || gtk_check_button_get_active (refine)
      || gtk_drop_down_get_selected (guide) != 2)
    return 6;
  actions.send (editor.id (), redo{});
  bauhaus::reset (GTK_WIDGET (mode));
  if (gtk_drop_down_get_selected (mode) != 0
      || gtk_drop_down_get_selected (guide) != 2
      || !gtk_check_button_get_active (refine))
    return 7;

  actions.send (editor.id (), replace_settings{ id, cacorrectrgb_settings{} });
  if (values () != defaults (cacorrectrgb_settings::name)
      || gtk_check_button_get_active (refine)
      || gtk_drop_down_get_selected (guide) != 1
      || gtk_spin_button_get_value (radius) != 5
      || gtk_spin_button_get_value (strength) != .5)
    return 8;

  gtk_test_widget_wait_for_draw (GTK_WIDGET (refine));
  _gesture (GTK_WIDGET (refine), "click 1");
  if (!gtk_check_button_get_active (refine))
    return 10;
  g_usleep (500 * G_TIME_SPAN_MILLISECOND);
  _gesture (GTK_WIDGET (refine), "click --repeat 2 --delay 80 1");
  if (gtk_check_button_get_active (refine))
    return 11;
  g_usleep (500 * G_TIME_SPAN_MILLISECOND);
  _gesture (GTK_WIDGET (refine), "click --repeat 2 --delay 80 1");
  if (gtk_check_button_get_active (refine))
    return 12;

  _gesture (GTK_WIDGET (refine),
            "mousedown 1 mousemove --window %1 0 0 mouseup 1");
  if (gtk_check_button_get_active (refine))
    return 13;

  refresh.reset ();
  panel.unbind ();
  auto reset = editor.current ();
  gtk_check_button_set_active (refine, true);
  gtk_drop_down_set_selected (guide, 0);
  gtk_spin_button_set_value (strength, 3);
  if (editor.current () != reset || editor.dragging ())
    return 9;
  gtk_window_destroy (window);
}
