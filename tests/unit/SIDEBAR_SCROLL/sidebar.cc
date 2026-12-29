/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/support/gtk_x11.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/desktop/input.h"

#include <cmath>
#include <string>

using namespace dt;

namespace
{
GtkWidget *
row (const char *name, int height)
{
  auto *label = gtk_label_new (name);
  gtk_widget_set_size_request (label, -1, height);
  return label;
}

GtkScrolledWindow *
scroller (GtkWidget *content)
{
  auto *scroll = GTK_SCROLLED_WINDOW (gtk_scrolled_window_new ());
  gtk_scrolled_window_set_policy (scroll, GTK_POLICY_NEVER, GTK_POLICY_ALWAYS);
  gtk_scrolled_window_set_overlay_scrolling (scroll, false);
  gtk_scrolled_window_set_kinetic_scrolling (scroll, false);
  gtk_scrolled_window_set_child (scroll, content);
  return scroll;
}

void
send (const std::string &args)
{
  int status;
  if (!g_spawn_command_line_sync (("xdotool " + args).c_str (), nullptr,
                                  nullptr, &status, nullptr)
      || status)
    g_error ("could not replay %s", args.c_str ());
}

void
expect (const char *target, const char *keys, double value, double expected)
{
  if (std::abs (value - expected) > 0.0001)
    g_error ("%s under %s moved %.6f, expected %.6f", target, keys, value,
             expected);
}

double
step (GtkAdjustment *adjustment)
{
  // gtk 3 and 4 use page size^(2/3), independently of the step increment
  return std::pow (gtk_adjustment_get_page_size (adjustment), 2. / 3.);
}
}

int
main ()
{
  gtk_init ();
  g_log_set_writer_func (dt::cases::popup_log, nullptr, nullptr);
  g_object_set (gtk_settings_get_default (), "gtk-enable-animations", false,
                nullptr);
  auto *window = GTK_WINDOW (gtk_window_new ());
  gtk_window_set_title (window, "dt-sidebar-scroll");
  gtk_window_set_decorated (window, false);
  gtk_window_set_default_size (window, 360, 550);

  auto *content = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  auto *background = row ("background", 70);
  auto *control = row ("wheel control", 65);
  auto *inner = scroller (row ("inner content", 600));
  auto *edge = scroller (row ("inner content at endpoint", 600));
  gtk_widget_set_size_request (GTK_WIDGET (inner), -1, 160);
  gtk_widget_set_size_request (GTK_WIDGET (edge), -1, 160);
  gtk_box_append (content, background);
  gtk_box_append (content, control);
  gtk_box_append (content, GTK_WIDGET (inner));
  gtk_box_append (content, GTK_WIDGET (edge));
  gtk_box_append (content, row ("tail", 1000));
  auto *outer = scroller (GTK_WIDGET (content));
  gtk_window_set_child (window, GTK_WIDGET (outer));

  int handled = 0, changes = 0;
  auto *child = gtk_event_controller_scroll_new (
      GTK_EVENT_CONTROLLER_SCROLL_BOTH_AXES);
  gtk::on (child, "scroll",
           [&] (GtkEventControllerScroll *, double, double)
             {
               ++handled;
               return true;
             });
  gtk_widget_add_controller (control, child);
  auto *outer_position = gtk_scrolled_window_get_vadjustment (outer);
  auto *inner_position = gtk_scrolled_window_get_vadjustment (inner);
  auto *edge_position = gtk_scrolled_window_get_vadjustment (edge);
  gtk::on (outer_position, "value-changed", [&] { ++changes; });

  gtk_window_present (window);
  gtk_test_widget_wait_for_draw (background);
  send ("search --onlyvisible --name ^dt-sidebar-scroll$ windowfocus --sync");
  const auto wheel = [&] (GtkWidget *target, const char *keys, int button)
    {
      graphene_rect_t bounds;
      if (!gtk_widget_compute_bounds (target, GTK_WIDGET (window), &bounds))
        g_error ("target outside window");
      const auto scale = gtk_widget_get_scale_factor (target);
      const auto move
          = "mousemove " + std::to_string (int ((bounds.origin.x + 4) * scale))
            + " " + std::to_string (int ((bounds.origin.y + 4) * scale));
      auto click = " click " + std::to_string (button);
      if (*keys)
        click = " keydown " + std::string (keys) + click + " keyup " + keys;
      send (move + click);
      gtk_test_widget_wait_for_draw (GTK_WIDGET (outer));
    };
  struct modifiers
  {
    const char *keys;
    bool off, on;
  };
  const modifiers matrix[] = {
    { "", false, true },
    { "Shift_L", false, false },
    { "Control_L", false, true },
    { "Control_L Alt_L", true, false },
    { "Control_L Alt_L Shift_L", false, false },
  };
  const auto reset = [&] (GtkAdjustment *position, double offset = 0.)
    {
      gtk_adjustment_set_value (position, offset);
      gtk_test_widget_wait_for_draw (GTK_WIDGET (outer));
      expect ("adjustment reset", "", gtk_adjustment_get_value (position),
              offset);
    };
  const auto inner_end = gtk_adjustment_get_upper (edge_position)
                         - gtk_adjustment_get_page_size (edge_position);
  reset (edge_position, inner_end);
  double scrollbar_step = 0.;
  for (bool by_default : { false, true })
    {
      bind_sidebar_scroll (outer, by_default);
      for (const auto &m : matrix)
        {
          const auto distance
              = (by_default ? m.on : m.off) ? step (outer_position) : 0.;
          reset (outer_position);
          changes = 0;
          wheel (background, m.keys, 5);
          expect ("background", m.keys,
                  gtk_adjustment_get_value (outer_position), distance);
          expect ("adjustment changes", m.keys, changes, distance != 0);

          reset (outer_position);
          handled = 0;
          wheel (control, m.keys, 5);
          expect ("claimed event", m.keys, handled, 1);
          expect ("outer beside control", m.keys,
                  gtk_adjustment_get_value (outer_position), 0);

          constexpr double interior = 100.;
          reset (inner_position, interior);
          wheel (GTK_WIDGET (inner), m.keys, 5);
          const auto nested = g_str_has_suffix (m.keys, "Shift_L")
                                  ? 0.
                                  : step (inner_position);
          expect ("inner", m.keys,
                  gtk_adjustment_get_value (inner_position) - interior,
                  nested);
          expect ("outer beside inner", m.keys,
                  gtk_adjustment_get_value (outer_position), 0);

          wheel (GTK_WIDGET (edge), m.keys, 5);
          expect ("inner at endpoint", m.keys,
                  gtk_adjustment_get_value (edge_position), inner_end);
          expect ("outer at inner endpoint", m.keys,
                  gtk_adjustment_get_value (outer_position), distance);
        }
      reset (outer_position);
      wheel (gtk_scrolled_window_get_vscrollbar (outer), "", 5);
      if (by_default)
        expect ("scrollbar", "", gtk_adjustment_get_value (outer_position),
                scrollbar_step);
      else
        scrollbar_step = gtk_adjustment_get_value (outer_position);
      const auto *keys = by_default ? "" : "Control_L Alt_L";
      const auto end = gtk_adjustment_get_upper (outer_position)
                       - gtk_adjustment_get_page_size (outer_position);
      auto *viewport = gtk_scrolled_window_get_child (outer);
      reset (outer_position, end - 100);
      wheel (viewport, keys, 4);
      expect ("up from interior", keys,
              gtk_adjustment_get_value (outer_position),
              end - 100 - step (outer_position));
      reset (outer_position);
      wheel (background, keys, 4);
      expect ("top endpoint", keys, gtk_adjustment_get_value (outer_position),
              0);
      reset (outer_position, end);
      wheel (viewport, keys, 5);
      expect ("bottom endpoint", keys,
              gtk_adjustment_get_value (outer_position), end);
    }
  reset (outer_position);
  auto *anchor = GTK_MENU_BUTTON (gtk_menu_button_new ());
  gtk_box_prepend (content, GTK_WIDGET (anchor));
  auto *popover = GTK_POPOVER (gtk_popover_new ());
  auto *popup_control = row ("popup control", 80);
  gtk_popover_set_child (popover, popup_control);
  gtk_menu_button_set_popover (anchor, GTK_WIDGET (popover));
  gtk_test_widget_wait_for_draw (GTK_WIDGET (anchor));
  unsigned popup_events = 0;
  bind_input (popup_control,
              { .scroll = [&] (pointer_sample point, double, double)
                  {
                    const auto chord
                        = GdkModifierType (GDK_CONTROL_MASK | GDK_ALT_MASK);
                    expect ("popup modifiers", "", point.modifiers,
                            popup_events == 0 ? GdkModifierType{} : chord);
                    ++popup_events;
                    return true;
                  } });
  gtk_menu_button_popup (anchor);
  gtk_test_widget_wait_for_draw (popup_control);
  wheel (popup_control, "", 5);
  wheel (popup_control, "Control_L Alt_L", 5);
  expect ("popup events", "", popup_events, 2);
  expect ("outer beside popup", "", gtk_adjustment_get_value (outer_position),
          0);
  gtk_window_destroy (window);
}
