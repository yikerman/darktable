/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <functional>
#include <gtk/gtk.h>

namespace dt
{
enum class drag_phase
{
  begin,
  update,
  end,
  cancel
};

struct pointer_sample
{
  double x, y; // logical coordinates in the receiving widget
  double pressure = 1;
  GdkModifierType modifiers{};
  GdkInputSource source = GDK_SOURCE_MOUSE;
  GdkScrollUnit unit = GDK_SCROLL_UNIT_WHEEL;
  unsigned button = GDK_BUTTON_PRIMARY;
  bool smooth = false;
};

struct input_handlers
{
  std::function<void (drag_phase, pointer_sample)> drag{};
  std::function<void (pointer_sample, int)> click{};
  std::function<void (pointer_sample)> motion{};
  std::function<void ()> leave{};
  std::function<void (pointer_sample)> secondary{};
  std::function<bool (pointer_sample, double, double)> scroll{};
  std::function<bool (guint, GdkModifierType)> key{};
  std::function<void (pointer_sample)> double_click{};
  std::function<void (pointer_sample)> middle{};
  bool capture = false;
  bool discrete = false;
  bool motion_on_enter = true;
  std::function<bool (pointer_sample)> press{};
  // capture a whole shortcut including the release after modifiers change
  std::function<bool (GdkEvent *)> event{};
  // choose the drag handler over the click handler on a secondary press
  std::function<bool ()> drag_secondary{};
  std::function<void (pointer_sample, double factor)> pinch{};
  // keep the second drag when the current tool has no double-click action
  std::function<bool ()> double_click_enabled{};
  // handle all mouse buttons on press, including the native click count
  std::function<bool (pointer_sample, int)> any_press{};
  // a barrel button press can finish the active tip gesture
  std::function<bool ()> finish_pen_stroke{};
};

// one binding per widget. callbacks capture their action target by value.
// unbinding or hiding ends an active gesture with cancel.
void bind_input (GtkWidget *widget, input_handlers handlers);
void unbind_input (GtkWidget *widget);
// the last pen motion over this binding reported non-full pressure
bool have_pen_pressure (GtkWidget *widget);
// bind after installing the content, then rebind to apply the preference
void bind_sidebar_scroll (GtkScrolledWindow *sidebar, bool scroll_by_default);
// replace a reader before its settings owner goes away
void bind_sidebar_scroll (GtkScrolledWindow *sidebar,
                          std::function<bool ()> scroll_by_default);
}
