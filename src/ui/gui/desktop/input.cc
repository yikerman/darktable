/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/desktop/input.h"
#include "ui/gtk_ffi.hpp"

#include <memory>
#include <utility>
#include <vector>

namespace dt
{
namespace
{
struct binding
{
  input_handlers handlers;
  std::vector<GtkEventController *> controllers;
  gtk::connections links;
  GtkGesture *active = nullptr;
  bool second_press = false, pen_pressure = false;
  double pinch = 1;
  pointer_sample start{}, last{}, cursor{};

  bool
  secondary_drag () const
  {
    return handlers.drag_secondary && handlers.drag_secondary ();
  }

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
  return *gtk::attached<owner> (widget);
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
  if (GTK_IS_GESTURE_STYLUS (controller))
    point.source = GDK_SOURCE_PEN;
  if (auto *event = gtk_event_controller_get_current_event (controller))
    {
      point.modifiers = _modifiers (gdk_event_get_modifier_state (event));
      // a discrete scroll controller reports wheel units even for a touchpad
      if (gdk_event_get_event_type (event) == GDK_SCROLL)
        point.smooth
            = gdk_scroll_event_get_direction (event) == GDK_SCROLL_SMOOTH;
      // the X11 event can name the virtual core pointer even for a pen
      if (gdk_event_get_device_tool (event))
        point.source = GDK_SOURCE_PEN;
      else if (auto *device = gdk_event_get_device (event);
               device && point.source != GDK_SOURCE_PEN)
        point.source = gdk_device_get_source (device);
      double pressure;
      if (point.source == GDK_SOURCE_PEN
          && gdk_event_get_axis (event, GDK_AXIS_PRESSURE, &pressure))
        point.pressure = pressure;
    }
  return point;
}

template <drag_phase phase>
static void
_drag (GtkGesture *gesture, double x, double y, const owner &state)
{
  auto *controller = GTK_EVENT_CONTROLLER (gesture);
  const bool pen = GTK_IS_GESTURE_STYLUS (gesture);
  const auto button
      = pen ? GDK_BUTTON_PRIMARY
            : gtk_gesture_single_get_button (GTK_GESTURE_SINGLE (gesture));
  if constexpr (phase == drag_phase::begin)
    {
      // the stylus and primary button gestures can both see a pen press
      auto *event = gtk_event_controller_get_current_event (controller);
      if (state->active
          || (pen && event
              && gdk_button_event_get_button (event) != GDK_BUTTON_PRIMARY)
          || (button == GDK_BUTTON_SECONDARY && !state->secondary_drag ())
          || (!pen
              && ((button == GDK_BUTTON_PRIMARY && state->second_press)
                  || (event && gdk_event_get_device_tool (event)))))
        return;
      state->active = gesture;
      state->start = _sample (controller, x, y);
      state->start.button = button;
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
      state->last.button = button;
      if constexpr (phase == drag_phase::end)
        state->active = nullptr;
    }
  state->handlers.drag (phase, state->last);
}

static void
_cancel (GtkGesture *gesture, const owner &state)
{
  if (state->active == gesture)
    state->cancel ();
}

static void
_motion (GtkEventControllerMotion *controller, double x, double y,
         const owner &state, bool enter)
{
  state->cursor = _sample (GTK_EVENT_CONTROLLER (controller), x, y);
  if (!enter && state->cursor.source == GDK_SOURCE_PEN)
    state->pen_pressure = state->cursor.pressure != 1;
  // a popover mapping under a stationary pointer can synthesize motion
  // with GDK_CURRENT_TIME, including on a later popup without another enter
  if (!state->handlers.motion_on_enter)
    {
      auto *event = gtk_event_controller_get_current_event (
          GTK_EVENT_CONTROLLER (controller));
      if (enter || !event || gdk_event_get_time (event) == GDK_CURRENT_TIME)
        return;
    }
  if (!state->active && state->handlers.motion)
    state->handlers.motion (state->cursor);
}

static void
_leave (const owner &state)
{
  if (!state->active)
    state->handlers.leave ();
}

static void
_button (GtkGestureClick *gesture, double x, double y, const owner &state)
{
  const auto button
      = gtk_gesture_single_get_button (GTK_GESTURE_SINGLE (gesture));
  if (button == GDK_BUTTON_SECONDARY && state->secondary_drag ())
    return;
  // GTK would cancel the tip and emit another stylus down for this press
  if (button == GDK_BUTTON_SECONDARY && GTK_IS_GESTURE_STYLUS (state->active)
      && state->handlers.finish_pen_stroke
      && state->handlers.finish_pen_stroke ())
    {
      state->active = nullptr;
      gtk_gesture_set_state (GTK_GESTURE (gesture),
                             GTK_EVENT_SEQUENCE_CLAIMED);
      state->handlers.drag (drag_phase::end, state->last);
      return;
    }
  gtk_gesture_set_state (GTK_GESTURE (gesture), GTK_EVENT_SEQUENCE_CLAIMED);
  auto &handler = button == GDK_BUTTON_MIDDLE ? state->handlers.middle
                                              : state->handlers.secondary;
  auto point = _sample (GTK_EVENT_CONTROLLER (gesture), x, y);
  point.button = button;
  handler (point);
}

static void
_primary (GtkGestureClick *gesture, int count, double x, double y,
          const owner &state)
{
  if (state->handlers.click)
    {
      gtk_gesture_set_state (GTK_GESTURE (gesture),
                             GTK_EVENT_SEQUENCE_CLAIMED);
      return;
    }
  auto point = _sample (GTK_EVENT_CONTROLLER (gesture), x, y);
  bool claimed = false;
  if (state->handlers.any_press)
    {
      point.button = gtk_gesture_single_get_current_button (
          GTK_GESTURE_SINGLE (gesture));
      claimed = state->handlers.any_press (point, count);
    }
  else if (state->handlers.press)
    claimed = state->handlers.press (point);
  if (state->links.empty ())
    return; // the press replaced this binding
  if (claimed)
    {
      gtk_gesture_set_state (GTK_GESTURE (gesture),
                             GTK_EVENT_SEQUENCE_CLAIMED);
      return;
    }
  state->second_press = state->handlers.double_click && count == 2
                        && (!state->handlers.double_click_enabled
                            || state->handlers.double_click_enabled ());
  if (!state->second_press || state->active)
    return;
  gtk_gesture_set_state (GTK_GESTURE (gesture), GTK_EVENT_SEQUENCE_CLAIMED);
  state->handlers.double_click (point);
}

struct sidebar_scroll
{
  std::function<bool ()> by_default;

  bool
  scrolls_panel (bool chord) const
  {
    return by_default () != chord;
  }
};
constexpr auto invert = GdkModifierType (GDK_CONTROL_MASK | GDK_ALT_MASK);

static bool
_scroll (GtkEventControllerScroll *scroll, double dx, double dy,
         const owner &state)
{
  // GDK wheel events can have no position. the pointer controller reports
  // enter and motion in widget coordinates, even during an active drag.
  auto point = _sample (GTK_EVENT_CONTROLLER (scroll), state->cursor.x,
                        state->cursor.y);
  point.unit = gtk_event_controller_scroll_get_unit (scroll);
  // gtk.c:595 - a control receives the unmodified step when Ctrl+Alt
  // has already selected the destination of the scroll
  const bool chord = point.modifiers == invert;
  if (chord || !point.modifiers)
    for (auto *widget
         = gtk_event_controller_get_widget (GTK_EVENT_CONTROLLER (scroll));
         widget && !GTK_IS_NATIVE (widget);
         widget = gtk_widget_get_parent (widget))
      if (const auto *mode = gtk::attached<sidebar_scroll> (widget))
        {
          if (mode->scrolls_panel (chord))
            return false;
          point.modifiers = {};
          break;
        }
  return state->handlers.scroll (point, dx, dy);
}

static bool
_key (GtkEventControllerKey *keys, guint key, GdkModifierType mods,
      const owner &state)
{
  auto *widget = gtk_event_controller_get_widget (GTK_EVENT_CONTROLLER (keys));
  // let the text widget finish preedit and handle its own editing shortcuts
  auto *root = gtk_widget_get_root (widget);
  auto *focus = root ? gtk_root_get_focus (root) : nullptr;
  if (!state->handlers.capture
      && (GTK_IS_EDITABLE (focus) || GTK_IS_TEXT_VIEW (focus)))
    return false;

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
  const auto slot = gtk::detach<owner> (widget);
  if (!slot)
    return {};
  const auto &state = *slot;
  // the end of a controller must not reach the handlers
  state->links.clear ();
  for (auto *controller : state->controllers)
    gtk_widget_remove_controller (widget, controller);
  return state;
}
}

void
bind_sidebar_scroll (GtkScrolledWindow *sidebar,
                     std::function<bool ()> scroll_by_default)
{
  auto *content = gtk_scrolled_window_get_child (sidebar);
  if (auto *mode = gtk::attached<sidebar_scroll> (content))
    {
      mode->by_default = std::move (scroll_by_default);
      return;
    }
  auto &mode
      = gtk::attach<sidebar_scroll> (content, std::move (scroll_by_default));
  // gtk.c:3473 - controls inside the viewport get the wheel before the gate
  auto *gate = gtk_event_controller_scroll_new (
      GTK_EVENT_CONTROLLER_SCROLL_BOTH_AXES);
  gtk_event_controller_set_propagation_phase (gate, GTK_PHASE_BUBBLE);
  gtk::on (gate, "scroll",
           [&mode] (GtkEventControllerScroll *scroll, double, double)
             {
               const auto mods
                   = _modifiers (gtk_event_controller_get_current_event_state (
                       GTK_EVENT_CONTROLLER (scroll)));
               return !mode.scrolls_panel (mods == invert);
             });
  gtk_widget_add_controller (content, gate);
}

void
bind_sidebar_scroll (GtkScrolledWindow *sidebar, bool scroll_by_default)
{
  bind_sidebar_scroll (sidebar,
                       [scroll_by_default] { return scroll_by_default; });
}

bool
have_pen_pressure (GtkWidget *widget)
{
  return _binding (widget)->pen_pressure;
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
  gtk::attach<owner> (widget, state);
  const auto link = [&] (auto *emitter, const char *signal, auto run)
    {
      state->links.push_back (gtk::connect (emitter, signal, std::move (run)));
    };
  const auto add = [&] (auto &pending)
    {
      auto *controller = GTK_EVENT_CONTROLLER (pending.get ());
      if (state->handlers.capture)
        gtk_event_controller_set_propagation_phase (controller,
                                                    GTK_PHASE_CAPTURE);
      state->controllers.push_back (controller);
      gtk_widget_add_controller (widget, controller);
      return pending.release ();
    };
  // each callback holds the binding, which it can replace

  GtkGesture *primary = nullptr;
  if (state->handlers.drag)
    {
      const auto drag = [&] (GtkGesture *gesture)
        {
          gtk::owned<GtkGesture> pending (gesture);
          const bool pen = GTK_IS_GESTURE_STYLUS (gesture);
          link (
              gesture, pen ? "down" : "drag-begin",
              [widget] (GtkGesture *from, double x, double y)
                { _drag<drag_phase::begin> (from, x, y, _binding (widget)); });
          link (gesture, pen ? "motion" : "drag-update",
                [widget] (GtkGesture *from, double x, double y)
                  {
                    _drag<drag_phase::update> (from, x, y, _binding (widget));
                  });
          link (gesture, pen ? "up" : "drag-end",
                [widget] (GtkGesture *from, double x, double y)
                  { _drag<drag_phase::end> (from, x, y, _binding (widget)); });
          link (gesture, "cancel", [widget] (GtkGesture *from)
                  { _cancel (from, _binding (widget)); });
          return add (pending);
        };
      primary = drag (gtk_gesture_drag_new ());
      drag (gtk_gesture_stylus_new ());
      if (state->handlers.drag_secondary)
        {
          auto *secondary = gtk_gesture_drag_new ();
          gtk_gesture_single_set_button (GTK_GESTURE_SINGLE (secondary),
                                         GDK_BUTTON_SECONDARY);
          drag (secondary);
        }
      link (widget, "unmap", [widget] { _binding (widget)->cancel (); });
    }
  if (state->handlers.click || state->handlers.double_click
      || state->handlers.press || state->handlers.any_press)
    {
      // group at the same propagation phase so claiming a drag cannot reset
      // the click count. GTK delivers to the last controller first
      gtk::owned<GtkGesture> click (gtk_gesture_click_new ());
      if (state->handlers.any_press)
        gtk_gesture_single_set_button (GTK_GESTURE_SINGLE (click.get ()), 0);
      link (click.get (), "pressed",
            [widget] (GtkGestureClick *from, int count, double x, double y)
              { _primary (from, count, x, y, _binding (widget)); });
      if (state->handlers.click)
        link (click.get (), "released",
              [widget] (GtkGestureClick *from, int count, double x, double y)
                {
                  if (gtk_widget_contains (widget, x, y))
                    _binding (widget)->handlers.click (
                        _sample (GTK_EVENT_CONTROLLER (from), x, y), count);
                });
      if (auto *added = add (click); primary)
        gtk_gesture_group (primary, added);
    }
  if (state->handlers.motion || state->handlers.leave
      || state->handlers.scroll)
    {
      gtk::owned<GtkEventController> motion (
          gtk_event_controller_motion_new ());
      for (const char *signal : { "motion", "enter" })
        link (motion.get (), signal,
              [widget, enter = std::string_view (signal) == "enter"] (
                  GtkEventControllerMotion *from, double x, double y)
                { _motion (from, x, y, _binding (widget), enter); });
      if (state->handlers.leave)
        link (motion.get (), "leave",
              [widget] { _leave (_binding (widget)); });
      add (motion);
    }
  for (const auto button : { GDK_BUTTON_SECONDARY, GDK_BUTTON_MIDDLE })
    {
      if (!(button == GDK_BUTTON_MIDDLE ? state->handlers.middle
                                        : state->handlers.secondary))
        continue;
      gtk::owned<GtkGesture> gesture (gtk_gesture_click_new ());
      gtk_gesture_single_set_button (GTK_GESTURE_SINGLE (gesture.get ()),
                                     button);
      link (gesture.get (), "pressed",
            [widget] (GtkGestureClick *from, int, double x, double y)
              { _button (from, x, y, _binding (widget)); });
      add (gesture);
    }
  if (state->handlers.pinch)
    {
      gtk::owned<GtkGesture> gesture (gtk_gesture_zoom_new ());
      link (gesture.get (), "begin",
            [widget] (GtkGesture *from)
              {
                const auto state = _binding (widget);
                state->cancel ();
                state->pinch = 1;
                gtk_gesture_set_state (from, GTK_EVENT_SEQUENCE_CLAIMED);
              });
      link (gesture.get (), "scale-changed",
            [widget] (GtkGestureZoom *from, double scale)
              {
                const auto state = _binding (widget);
                double x, y;
                if (scale > 0
                    && gtk_gesture_get_bounding_box_center (GTK_GESTURE (from),
                                                            &x, &y))
                  state->handlers.pinch (
                      _sample (GTK_EVENT_CONTROLLER (from), x, y),
                      scale / std::exchange (state->pinch, scale));
              });
      add (gesture);
    }
  if (state->handlers.scroll)
    {
      gtk::owned<GtkEventController> scroll (
          gtk_event_controller_scroll_new (GtkEventControllerScrollFlags (
              GTK_EVENT_CONTROLLER_SCROLL_BOTH_AXES
              | (state->handlers.discrete
                     ? GTK_EVENT_CONTROLLER_SCROLL_DISCRETE
                     : 0))));
      link (scroll.get (), "scroll",
            [widget] (GtkEventControllerScroll *from, double dx, double dy)
              { return _scroll (from, dx, dy, _binding (widget)); });
      add (scroll);
    }
  if (state->handlers.key || state->handlers.drag)
    {
      gtk::owned<GtkEventController> keys (gtk_event_controller_key_new ());
      link (keys.get (), "key-pressed",
            [widget] (GtkEventControllerKey *from, guint key, guint,
                      GdkModifierType modifiers)
              { return _key (from, key, modifiers, _binding (widget)); });
      add (keys);
    }

  if (state->handlers.event)
    {
      gtk::owned<GtkEventController> events (
          gtk_event_controller_legacy_new ());
      link (events.get (), "event",
            [widget] (GtkEventControllerLegacy *, GdkEvent *event)
              { return _binding (widget)->handlers.event (event); });
      add (events);
    }

  // notify only after replacement. the callback can itself rebind this widget.
  if (previous)
    previous->cancel ();
}
}
