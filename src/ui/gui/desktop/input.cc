/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/desktop/input.h"

#include <memory>
#include <utility>
#include <vector>

namespace dt
{
namespace
{
constexpr char binding_key[] = "dt-input";

struct binding
{
  input_handlers handlers;
  std::vector<GtkEventController *> controllers;
  GtkGesture *active = nullptr;
  bool second_press = false;
  pointer_sample start{}, last{}, cursor{};
  gulong unmap = 0;

  void
  cancel ()
  {
    if (std::exchange (active, nullptr))
      handlers.drag (drag_phase::cancel, last);
  }
};

// a callback can replace the binding synchronously
using owner = std::shared_ptr<binding>;
static owner
_binding (GtkWidget *widget)
{
  return *static_cast<owner *> (
      g_object_get_data (G_OBJECT (widget), binding_key));
}

static GdkModifierType
_modifiers (GdkModifierType state)
{
  return static_cast<GdkModifierType> (
      state & gtk_accelerator_get_default_mod_mask ());
}

static pointer_sample
_sample (GtkEventController *controller, double x, double y)
{
  pointer_sample point{ x, y };
  if (auto *event = gtk_event_controller_get_current_event (controller))
    {
      point.modifiers = _modifiers (gdk_event_get_modifier_state (event));
      if (auto *device = gdk_event_get_device (event))
        point.source = gdk_device_get_source (device);
      double pressure;
      if (gdk_event_get_axis (event, GDK_AXIS_PRESSURE, &pressure))
        point.pressure = pressure;
    }
  if (GTK_IS_GESTURE_STYLUS (controller))
    point.source = GDK_SOURCE_PEN;
  return point;
}

template <drag_phase phase>
static void
_drag (GtkGesture *gesture, double x, double y, GtkWidget *widget)
{
  auto state = _binding (widget);
  auto *controller = GTK_EVENT_CONTROLLER (gesture);
  const bool pen = GTK_IS_GESTURE_STYLUS (gesture);
  if constexpr (phase == drag_phase::begin)
    {
      // the stylus and primary button gestures can both see a pen press
      auto *event = gtk_event_controller_get_current_event (controller);
      if (state->active
          || (!pen
              && (state->second_press
                  || (event && gdk_event_get_device_tool (event)))))
        return;
      state->active = gesture;
      state->start = _sample (controller, x, y);
      state->last = state->start;
      if (gtk_gesture_is_active (gesture))
        gtk_gesture_set_state (gesture, GTK_EVENT_SEQUENCE_CLAIMED);
    }
  else
    {
      if (state->active != gesture)
        return;
      if (!pen)
        {
          x += state->start.x;
          y += state->start.y;
        }
      state->last = _sample (controller, x, y);
      if constexpr (phase == drag_phase::end)
        state->active = nullptr;
    }
  state->handlers.drag (phase, state->last);
}

static void
_cancel (GtkGesture *gesture, GdkEventSequence *, GtkWidget *widget)
{
  auto state = _binding (widget);
  if (state->active == gesture)
    state->cancel ();
}

static void
_unmap (GtkWidget *widget, gpointer)
{
  _binding (widget)->cancel ();
}

static void
_motion (GtkEventControllerMotion *controller, double x, double y,
         GtkWidget *widget)
{
  const auto state = _binding (widget);
  state->cursor = _sample (GTK_EVENT_CONTROLLER (controller), x, y);
  if (!state->active && state->handlers.motion)
    state->handlers.motion (state->cursor);
}

static void
_leave (GtkEventControllerMotion *, GtkWidget *widget)
{
  const auto state = _binding (widget);
  if (!state->active)
    state->handlers.leave ();
}

static void
_secondary (GtkGestureClick *gesture, int, double x, double y,
            GtkWidget *widget)
{
  gtk_gesture_set_state (GTK_GESTURE (gesture), GTK_EVENT_SEQUENCE_CLAIMED);
  _binding (widget)->handlers.secondary (
      _sample (GTK_EVENT_CONTROLLER (gesture), x, y));
}

static void
_primary (GtkGestureClick *gesture, int count, double x, double y,
          GtkWidget *widget)
{
  const auto state = _binding (widget);
  state->second_press = count == 2;
  if (!state->second_press || state->active)
    return;
  gtk_gesture_set_state (GTK_GESTURE (gesture), GTK_EVENT_SEQUENCE_CLAIMED);
  state->handlers.double_click (
      _sample (GTK_EVENT_CONTROLLER (gesture), x, y));
}

static gboolean
_scroll (GtkEventControllerScroll *scroll, double dx, double dy,
         GtkWidget *widget)
{
  // GDK wheel events can have no position. the pointer controller reports
  // enter and motion in widget coordinates, even during an active drag.
  const auto state = _binding (widget);
  auto point = _sample (GTK_EVENT_CONTROLLER (scroll), state->cursor.x,
                        state->cursor.y);
  point.unit = gtk_event_controller_scroll_get_unit (scroll);
  return state->handlers.scroll (point, dx, dy);
}

static gboolean
_key (GtkEventControllerKey *keys, guint key, guint, GdkModifierType mods,
      GtkWidget *widget)
{
  // let the text widget finish preedit and handle its own editing shortcuts
  auto *root = gtk_widget_get_root (widget);
  auto *focus = root ? gtk_root_get_focus (root) : nullptr;
  if (GTK_IS_EDITABLE (focus) || GTK_IS_TEXT_VIEW (focus))
    return false;

  auto state = _binding (widget);
  if (key == GDK_KEY_Escape && state->active)
    {
      state->cancel ();
      return true;
    }
  if (!state->handlers.key)
    return false;
  if (auto *event
      = gtk_event_controller_get_current_event (GTK_EVENT_CONTROLLER (keys));
      event && gdk_keyval_to_lower (key) == gdk_keyval_to_upper (key))
    mods = static_cast<GdkModifierType> (
        mods & ~gdk_key_event_get_consumed_modifiers (event));
  return state->handlers.key (gdk_keyval_to_lower (key), _modifiers (mods));
}

static owner
_detach (GtkWidget *widget)
{
  std::unique_ptr<owner> slot (static_cast<owner *> (
      g_object_steal_data (G_OBJECT (widget), binding_key)));
  if (!slot)
    return {};
  const auto &state = *slot;
  if (state->unmap)
    g_signal_handler_disconnect (widget, state->unmap);
  for (auto *controller : state->controllers)
    {
      g_signal_handlers_disconnect_by_data (controller, widget);
      gtk_widget_remove_controller (widget, controller);
    }
  return state;
}
}

void
unbind_input (GtkWidget *widget)
{
  if (auto state = _detach (widget))
    state->cancel ();
}

void
bind_input (GtkWidget *widget, input_handlers handlers)
{
  auto previous = _detach (widget);
  auto state = std::make_shared<binding> ();
  state->handlers = std::move (handlers);
  g_object_set_data_full (G_OBJECT (widget), binding_key, new owner (state),
                          [] (gpointer data)
                            { delete static_cast<owner *> (data); });

  auto attach = [&] (auto *object, const char *signal, GCallback callback)
    {
      auto *controller = GTK_EVENT_CONTROLLER (object);
      state->controllers.push_back (controller);
      g_signal_connect_object (controller, signal, callback, widget,
                               G_CONNECT_DEFAULT);
      gtk_widget_add_controller (widget, controller);
    };
  GtkGesture *primary = nullptr;
  if (state->handlers.drag)
    {
      primary = gtk_gesture_drag_new ();
      for (auto *gesture : { primary, gtk_gesture_stylus_new () })
        {
          const bool pen = GTK_IS_GESTURE_STYLUS (gesture);
          attach (gesture, pen ? "down" : "drag-begin",
                  G_CALLBACK (_drag<drag_phase::begin>));
          g_signal_connect_object (gesture, pen ? "motion" : "drag-update",
                                   G_CALLBACK (_drag<drag_phase::update>),
                                   widget, G_CONNECT_DEFAULT);
          g_signal_connect_object (gesture, pen ? "up" : "drag-end",
                                   G_CALLBACK (_drag<drag_phase::end>), widget,
                                   G_CONNECT_DEFAULT);
          g_signal_connect_object (gesture, "cancel", G_CALLBACK (_cancel),
                                   widget, G_CONNECT_DEFAULT);
        }
      state->unmap
          = g_signal_connect (widget, "unmap", G_CALLBACK (_unmap), nullptr);
    }
  if (state->handlers.double_click)
    {
      // group at the same propagation phase so claiming a drag cannot reset
      // the click count. GTK delivers to the last controller first
      auto *click = gtk_gesture_click_new ();
      attach (click, "pressed", G_CALLBACK (_primary));
      if (primary)
        gtk_gesture_group (primary, click);
    }
  if (state->handlers.motion || state->handlers.leave
      || state->handlers.scroll)
    {
      auto *motion = gtk_event_controller_motion_new ();
      attach (motion, "motion", G_CALLBACK (_motion));
      g_signal_connect_object (motion, "enter", G_CALLBACK (_motion), widget,
                               G_CONNECT_DEFAULT);
      if (state->handlers.leave)
        g_signal_connect_object (motion, "leave", G_CALLBACK (_leave), widget,
                                 G_CONNECT_DEFAULT);
    }
  if (state->handlers.secondary)
    {
      auto *gesture = gtk_gesture_click_new ();
      gtk_gesture_single_set_button (GTK_GESTURE_SINGLE (gesture),
                                     GDK_BUTTON_SECONDARY);
      attach (gesture, "pressed", G_CALLBACK (_secondary));
    }
  if (state->handlers.scroll)
    attach (gtk_event_controller_scroll_new (
                GTK_EVENT_CONTROLLER_SCROLL_BOTH_AXES),
            "scroll", G_CALLBACK (_scroll));
  if (state->handlers.key || state->handlers.drag)
    attach (gtk_event_controller_key_new (), "key-pressed", G_CALLBACK (_key));

  // notify only after replacement. the callback can itself rebind this widget.
  if (previous)
    previous->cancel ();
}
}
