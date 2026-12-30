/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/desktop/input.h"

#include <string>
#include <vector>

using namespace dt;

static void
_send (const std::string &sequence)
{
  const auto command = "xdotool " + sequence;
  int status;
  if (!g_spawn_command_line_sync (command.c_str (), nullptr, nullptr, &status,
                                  nullptr)
      || status)
    g_error ("could not replay %s", sequence.c_str ());
}

static void
_wait (auto ready)
{
  const auto deadline = g_get_monotonic_time () + 2 * G_TIME_SPAN_SECOND;
  while (!ready () && g_get_monotonic_time () < deadline)
    {
      while (g_main_context_iteration (nullptr, false))
        {
        }
      g_usleep (1000);
    }
  if (!ready ())
    g_error ("input timed out");
}

static GtkGesture *
_pen (GtkWidget *widget)
{
  GListModel *controllers = gtk_widget_observe_controllers (widget);
  GtkGesture *pen = nullptr;
  for (guint i = 0; i < g_list_model_get_n_items (controllers); ++i)
    {
      auto *controller = g_list_model_get_item (controllers, i);
      if (GTK_IS_GESTURE_STYLUS (controller))
        pen = GTK_GESTURE (controller);
      else
        g_object_unref (controller);
    }
  g_object_unref (controllers);
  return pen;
}

int
main ()
{
  g_setenv ("GTK_IM_MODULE", "gtk-im-context-simple", true);
  gtk_init ();
  auto *window = GTK_WINDOW (gtk_window_new ());
  gtk_window_set_title (window, "dt-input");
  gtk_window_set_decorated (window, false);
  auto *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
  gtk_window_set_child (window, box);
  auto *label = gtk_label_new ("gesture");
  gtk_widget_set_size_request (label, 240, 100);
  gtk_widget_set_margin_start (label, 30);
  gtk_widget_set_margin_top (label, 20);
  gtk_box_append (GTK_BOX (box), label);
  auto *control = gtk_drawing_area_new ();
  gtk_widget_set_size_request (control, 240, 60);
  gtk_widget_set_focusable (control, true);
  gtk_box_append (GTK_BOX (box), control);
  auto *entry = gtk_entry_new ();
  gtk_box_append (GTK_BOX (box), entry);

  int keys = 0, secondary = 0, scroll = 0, motion = 0, doubles = 0;
  std::vector<drag_phase> phases;
  std::vector<pointer_sample> samples;
  bind_input (label,
              { .drag =
                    [&] (drag_phase phase, pointer_sample point)
                  {
                    phases.push_back (phase);
                    samples.push_back (point);
                  },
                .motion = [&] (pointer_sample) { ++motion; },
                .secondary =
                    [&] (pointer_sample point)
                  {
                    if (point.x != 80 || point.y != 50
                        || point.modifiers != GDK_SHIFT_MASK)
                      g_error ("secondary click in wrong space");
                    ++secondary;
                  },
                .scroll =
                    [&] (pointer_sample point, double dx, double dy)
                  {
                    if (point.x != 80 || point.y != 50 || dx != 0 || dy != -1
                        || point.unit != GDK_SCROLL_UNIT_WHEEL)
                      g_error ("unexpected scroll at %.1f %.1f by %.1f %.1f",
                               point.x, point.y, dx, dy);
                    ++scroll;
                    return true;
                  },
                .double_click =
                    [&] (pointer_sample point)
                  {
                    if (point.x != 50 || point.y != 16)
                      g_error ("double click in wrong space");
                    ++doubles;
                  } });
  bind_input (GTK_WIDGET (window),
              { .key = [&] (guint key, GdkModifierType mods)
                  {
                    if (key != GDK_KEY_k || mods != GDK_CONTROL_MASK)
                      return false;
                    ++keys;
                    return true;
                  } });
  gtk_window_present (window);
  gtk_widget_grab_focus (control);
  gtk_test_widget_wait_for_draw (label);
  _send ("search --onlyvisible --name ^dt-input$ windowfocus --sync");
  _wait ([&] { return gtk_window_is_active (window); });

  const int scale = gtk_widget_get_scale_factor (label);
  auto move = [scale] (int x, int y)
    {
      return "mousemove " + std::to_string (x * scale) + " "
             + std::to_string (y * scale);
    };
  _send ("key ctrl+k " + move (50, 30) + " mousedown 1");
  _wait ([&] { return !phases.empty () && keys; });
  _send (move (110, 70));
  _wait ([&] { return phases.size () >= 2; });
  _send ("mouseup 1 keydown Shift click 3 keyup Shift click 4");
  _wait ([&] { return secondary && scroll; });
  if (!motion || keys != 1 || secondary != 1 || scroll != 1
      || phases
             != std::vector{ drag_phase::begin, drag_phase::update,
                             drag_phase::end }
      || samples.front ().x != 20 || samples.front ().y != 10
      || samples.back ().x != 80 || samples.back ().y != 50)
    return 1;

  std::vector<GdkModifierType> wheel;
  const auto receive = [&] (pointer_sample p, double, double)
    {
      wheel.push_back (p.modifiers);
      return true;
    };
  bind_input (control, { .scroll = receive });
  const auto invert = GdkModifierType (GDK_CONTROL_MASK | GDK_ALT_MASK);
  const std::string override_scroll
      = "keydown ctrl keydown alt click 4 keyup alt keyup ctrl";
  _send (move (50, 150) + " " + override_scroll);
  _wait ([&] { return !wheel.empty (); });
  if (wheel.front () != invert)
    return 10;
  auto *sidebar = GTK_SCROLLED_WINDOW (gtk_scrolled_window_new ());
  auto *child = gtk_drawing_area_new ();
  gtk_widget_set_size_request (child, 100, 800);
  gtk_widget_set_size_request (GTK_WIDGET (sidebar), 150, 120);
  gtk_scrolled_window_set_child (sidebar, child);
  gtk_box_append (GTK_BOX (box), GTK_WIDGET (sidebar));
  gtk_test_widget_wait_for_draw (child);
  bind_input (child, { .scroll = receive });
  graphene_rect_t bounds;
  if (!gtk_widget_compute_bounds (GTK_WIDGET (sidebar), GTK_WIDGET (window),
                                  &bounds))
    return 11;
  _send (move (bounds.origin.x + 30, bounds.origin.y + 30));
  auto *adjustment = gtk_scrolled_window_get_vadjustment (sidebar);
  for (bool by_default : { false, true })
    {
      bind_sidebar_scroll (sidebar, by_default);
      wheel.clear ();
      gtk_adjustment_set_value (adjustment, 100);
      _send (by_default ? "click 4" : override_scroll);
      _wait ([&] { return gtk_adjustment_get_value (adjustment) < 100; });
      _send (by_default ? override_scroll : "click 4");
      _send ("keydown ctrl click 4 keyup ctrl keydown shift click 4 keyup "
             "shift keydown ctrl keydown alt keydown shift click 4 keyup "
             "shift keyup alt keyup ctrl");
      _wait ([&] { return wheel.size () >= 4; });
      if (wheel
          != std::vector<GdkModifierType>{
              {},
              GDK_CONTROL_MASK,
              GDK_SHIFT_MASK,
              GdkModifierType (invert | GDK_SHIFT_MASK) })
        return 12;
    }
  gtk_box_remove (GTK_BOX (box), GTK_WIDGET (sidebar));
  phases.clear ();
  _send (move (80, 36) + " click --repeat 2 --delay 50 1 " + move (125, 95)
         + " click 1");
  _wait ([&] { return phases.size () >= 4; });
  if (doubles != 1
      || phases
             != std::vector{ drag_phase::begin, drag_phase::end,
                             drag_phase::begin, drag_phase::end })
    return 9;

  phases.clear ();
  bind_input (control, { .drag = [&] (drag_phase phase, pointer_sample)
                           { phases.push_back (phase); } });
  _send (move (50, 150) + " mousedown 1 key Escape mouseup 1");
  _wait ([&] { return phases.size () >= 2; });
  if (phases != std::vector{ drag_phase::begin, drag_phase::cancel })
    return 6;

  gtk_widget_grab_focus (entry);
  _send ("key ctrl+shift+u 4 1 Return ctrl+k");
  _wait ([&] { return gtk_editable_get_text (GTK_EDITABLE (entry))[0]; });
  if (std::string (gtk_editable_get_text (GTK_EDITABLE (entry))) != "A"
      || keys != 1)
    return 2;

  if (phases.size () != 2)
    return 7;
  // replay tablet signals through the installed gesture on displays without a
  // tablet
  auto *pen = _pen (label);
  phases.clear ();
  g_signal_emit_by_name (pen, "down", 8., 9.);
  g_signal_emit_by_name (pen, "motion", 13., 14.);
  g_signal_emit_by_name (pen, "cancel", nullptr);
  g_signal_emit_by_name (pen, "up", 15., 16.);
  if (phases
          != std::vector{ drag_phase::begin, drag_phase::update,
                          drag_phase::cancel }
      || samples.back ().source != GDK_SOURCE_PEN || samples.back ().x != 13)
    return 3;

  phases.clear ();
  g_signal_emit_by_name (pen, "down", 1., 2.);
  unbind_input (label);
  g_signal_emit_by_name (pen, "motion", 3., 4.);
  if (phases != std::vector{ drag_phase::begin, drag_phase::cancel })
    return 4;
  g_object_unref (pen);

  bool drawing = false;
  bind_input (label, { .drag = [&] (drag_phase phase, pointer_sample)
                         { phases.push_back (phase); },
                       .secondary = [&] (pointer_sample) { ++secondary; },
                       .finish_pen_stroke = [&] { return drawing; } });
  pen = _pen (label);
  for (const bool brush : { false, true })
    {
      drawing = brush;
      secondary = 0;
      phases.clear ();
      g_signal_emit_by_name (pen, "down", 8., 9.);
      _send (move (80, 51) + " click 3");
      _wait ([&] { return secondary || phases.size () == 2; });
      g_signal_emit_by_name (pen, "cancel", nullptr);
      g_signal_emit_by_name (pen, "up", 8., 9.);
      if (secondary != int (!brush)
          || phases
                 != std::vector{ drag_phase::begin, brush
                                                        ? drag_phase::end
                                                        : drag_phase::cancel })
        return 14;
    }
  phases.clear ();
  g_signal_emit_by_name (pen, "down", 8., 9.);
  g_signal_emit_by_name (pen, "cancel", nullptr);
  if (phases != std::vector{ drag_phase::begin, drag_phase::cancel })
    return 15;
  g_object_unref (pen);
  unbind_input (label);

  for (const bool replace : { false, true })
    {
      int presses = 0, resets = 0;
      bind_input (control,
                  { .double_click = [&] (pointer_sample) { ++resets; },
                    .press =
                        [&] (pointer_sample)
                      {
                        if (++presses == 2 && replace)
                          bind_input (control, {});
                        return false;
                      } });
      _send (move (50, 150) + " click --repeat 2 --delay 50 1");
      _wait ([&] { return presses == 2; });
      if (resets != (replace ? 0 : 1))
        return 13;
      unbind_input (control);
    }

  // a canceled edit may immediately rebind to the newly selected instance
  bind_input (label, { .drag = [&] (drag_phase phase, pointer_sample)
                         {
                           if (phase == drag_phase::cancel)
                             bind_input (label, { .drag = [&] (drag_phase,
                                                               pointer_sample)
                                                    { ++keys; } });
                         } });
  pen = _pen (label);
  g_signal_emit_by_name (pen, "down", 5., 6.);
  bind_input (label, {});
  g_object_unref (pen);
  pen = _pen (label);
  if (!pen)
    return 8;
  gtk_window_destroy (window);
  g_signal_emit_by_name (pen, "down", 8., 9.);
  g_object_unref (pen);
  return keys == 1 ? 0 : 5;
}
