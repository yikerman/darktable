/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

// GTK 4.18 deprecates all X11 API together with the backend, without
// replacement
#define GDK_DISABLE_DEPRECATION_WARNINGS

#include "ui/gui/display.hpp"
#include "ui/gui/presenter_wayland.hpp"

#include <X11/extensions/Xrandr.h>
#include <gdk/x11/gdkx.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>

namespace dt
{
double
settled_headroom (double peak)
{
  // the margin keeps an exact step from losing itself to rounding
  return std::exp2 (std::floor (std::log2 (std::max (peak, 1.)) * 8 + 1e-4)
                    / 8);
}

// ICC Profiles in X, 0.4: _ICC_PROFILE of the root window is for the first
// Xinerama screen, _ICC_PROFILE_n for the n-th
static Atom
_profile_atom (GdkMonitor *monitor)
{
  auto *display = gdk_monitor_get_display (monitor);
  auto *x = gdk_x11_display_get_xdisplay (display);
  int count = 0, index = 0;
  // RandR numbers the primary monitor first. GDK keeps the order of its own
  // list
  auto *monitors = XRRGetMonitors (
      x, gdk_x11_display_get_xrootwindow (display), True, &count);
  const auto output = gdk_x11_monitor_get_output (monitor);
  for (int i = 0; i < count; ++i)
    if (monitors[i].noutput && monitors[i].outputs[0] == output)
      index = i;
  if (monitors)
    XRRFreeMonitors (monitors);
  const auto name = index ? "_ICC_PROFILE_" + std::to_string (index)
                          : std::string ("_ICC_PROFILE");
  return gdk_x11_get_xatom_by_name_for_display (display, name.c_str ());
}

static std::optional<bound_target>
_published (GdkDisplay *display, Atom name)
{
  Atom type;
  int format;
  unsigned long items = 0, rest;
  unsigned char *bytes = nullptr;
  XGetWindowProperty (gdk_x11_display_get_xdisplay (display),
                      gdk_x11_display_get_xrootwindow (display), name, 0,
                      64 * 1024 * 1024 / 4, False, AnyPropertyType, &type,
                      &format, &items, &rest, &bytes);
  const std::unique_ptr<unsigned char, decltype (&XFree)> owner (bytes, XFree);
  if (!items || format != 8 || rest)
    return {};
  try
    {
      auto target = bind_target ({ DT_COLORSPACE_FILE, "",
                                   DT_INTENT_RELATIVE_COLORIMETRIC, 0,
                                   DT_HDR_REFERENCE_WHITE_NITS },
                                 pinned_asset ({ bytes, items }));
      if (target.model == color_model::rgb)
        return target;
    }
  catch (const std::invalid_argument &)
    {
    } // a broken profile describes no monitor
  return {};
}

struct window_display::state
{
  GtkWindow *window;
  GdkDisplay *display;
  GListModel *monitors;
  bound_target preference;
  listener changed{}; // unset until the owner holds the display
  display_output current;
  const bool managed, x11;

  GdkSurface *surface = nullptr;
  std::unique_ptr<wayland_headroom> feedback{};
  std::optional<double> headroom{}; // reported
  double settled = 1;
  guint timer = 0;

  state (GtkWindow *w, bound_target p, listener l)
      : window (w), display (gtk_widget_get_display (GTK_WIDGET (w))),
        monitors (gdk_display_get_monitors (display)),
        preference (std::move (p)), current{ preference, preference },
        managed (color_managed (display)), x11 (GDK_IS_X11_DISPLAY (display))
  {
    g_signal_connect (
        window, "map",
        G_CALLBACK (+[] (GtkWidget *, state *s) { s->attach (); }), this);
    g_signal_connect (
        window, "unmap",
        G_CALLBACK (+[] (GtkWidget *, state *s) { s->detach (); }), this);
    g_signal_connect_swapped (monitors, "items-changed",
                              G_CALLBACK (+[] (state *s) { s->update (); }),
                              this);
    if (x11)
      {
        auto *x = gdk_x11_display_get_xdisplay (display);
        const auto root = gdk_x11_display_get_xrootwindow (display);
        XWindowAttributes attributes;
        XGetWindowAttributes (x, root, &attributes);
        XSelectInput (x, root,
                      attributes.your_event_mask | PropertyChangeMask);
        g_signal_connect (
            display, "xevent",
            G_CALLBACK (+[] (GdkDisplay *, XEvent *event, state *s) -> gboolean
                          {
                            // any of them, since a new primary monitor changes
                            // the numbers
                            if (event->type == PropertyNotify
                                && event->xproperty.window
                                       == gdk_x11_display_get_xrootwindow (
                                           s->display)
                                && g_str_has_prefix (
                                    gdk_x11_get_xatom_name_for_display (
                                        s->display, event->xproperty.atom),
                                    "_ICC_PROFILE"))
                              s->update ();
                            return false;
                          }),
            this);
      }
    if (gtk_widget_get_mapped (GTK_WIDGET (window)))
      attach ();
    else
      update ();
    changed = std::move (l);
  }

  ~state ()
  {
    detach ();
    g_signal_handlers_disconnect_by_data (display, this);
    g_signal_handlers_disconnect_by_data (monitors, this);
    if (window)
      g_signal_handlers_disconnect_by_data (window, this);
  }

  void
  attach ()
  {
    surface = gtk_native_get_surface (GTK_NATIVE (window));
    const auto moved = G_CALLBACK (+[] (state *s) { s->update (); });
    for (const char *signal :
         { "enter-monitor", "leave-monitor", "notify::scale" })
      g_signal_connect_swapped (surface, signal, moved, this);
    if (managed)
      feedback = std::make_unique<wayland_headroom> (
          surface, [this] (double peak) { report (peak); });
    update ();
  }

  void
  detach ()
  {
    if (timer)
      g_source_remove (std::exchange (timer, 0));
    feedback.reset ();
    headroom.reset ();
    if (surface)
      g_signal_handlers_disconnect_by_data (std::exchange (surface, nullptr),
                                            this);
  }

  // compositors describe every step of a brightness animation, and each
  // change renders the photograph again. at most one a second gets through
  void
  report (double peak)
  {
    const bool first = !std::exchange (headroom, peak);
    if (first)
      settle ();
    else if (!timer && settled_headroom (peak) != settled)
      timer = g_timeout_add (
          1000,
          [] (gpointer data) -> gboolean
            {
              auto &s = *static_cast<state *> (data);
              s.timer = 0;
              s.settle ();
              return G_SOURCE_REMOVE;
            },
          this);
  }

  void
  settle ()
  {
    settled = settled_headroom (*headroom);
    update ();
  }

  display_output
  resolve ()
  {
    display_output next{ preference, preference,
                         surface ? gdk_surface_get_scale (surface)
                                 : current.scale };
    if (managed)
      next.image = bind_target (
          { DT_COLORSPACE_LIN_REC2020, "", DT_INTENT_RELATIVE_COLORIMETRIC, 0,
            float (settled * DT_HDR_REFERENCE_WHITE_NITS) });
    else if (x11 && surface)
      {
        auto *monitor = gdk_display_get_monitor_at_surface (display, surface);
        const auto published
            = monitor ? _published (display, _profile_atom (monitor))
                      : std::nullopt;
        if (published && !preference.profile)
          next.image = next.device = *published;
      }
    return next;
  }

  void
  update ()
  {
    auto next = resolve ();
    if (next == current)
      return;
    const auto previous = std::exchange (current, std::move (next));
    if (changed)
      changed (previous);
  }
};

window_display::window_display (GtkWindow *window, bound_target preference,
                                listener changed)
    : data (std::make_unique<state> (window, std::move (preference),
                                     std::move (changed)))
{
  g_object_add_weak_pointer (G_OBJECT (window),
                             reinterpret_cast<gpointer *> (&data->window));
}

window_display::~window_display ()
{
  if (data->window)
    g_object_remove_weak_pointer (
        G_OBJECT (data->window), reinterpret_cast<gpointer *> (&data->window));
}

const display_output &
window_display::output () const
{
  return data->current;
}

void
window_display::prefer (bound_target preference)
{
  data->preference = std::move (preference);
  data->update ();
}
}
