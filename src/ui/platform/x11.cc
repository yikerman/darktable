/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

// GTK 4.18 deprecates all X11 API together with the backend, without
// replacement
#define GDK_DISABLE_DEPRECATION_WARNINGS

#include "ui/gtk_ffi.hpp"
#include "ui/platform/display.hpp"

#include <X11/extensions/Xrandr.h>
#include <gdk/x11/gdkx.h>

#include <string>
#include <utility>
#ifdef DT_COLORD
#include <colord.h>
#endif

namespace dt::platform
{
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

#ifdef DT_COLORD
static monitor_icc
_colord (const std::string &connector, GCancellable *stop)
{
  // libcolord 1.4.8's sync wrappers iterate the global main context, which
  // would dispatch GTK callbacks on this worker
  g_autoptr (GMainContext) context = g_main_context_new ();
  g_autoptr (GMainContextPusher) scope = g_main_context_pusher_new (context);
  const auto call
      = [context, stop] (auto *self, auto start, auto finish, auto... args)
    {
      g_autoptr (GAsyncResult) reply = nullptr;
      start (
          self, args..., stop,
          [] (GObject *, GAsyncResult *result, gpointer data) noexcept
            {
              *static_cast<GAsyncResult **> (data)
                  = G_ASYNC_RESULT (g_object_ref (result));
            },
          &reply);
      while (!reply)
        g_main_context_iteration (context, true);
      return finish (self, reply, nullptr);
    };
  g_autoptr (CdClient) client
      = CD_CLIENT (g_object_new (CD_TYPE_CLIENT, nullptr));
  if (!call (client, cd_client_connect, cd_client_connect_finish))
    return {};
  g_autoptr (CdDevice) device
      = call (client, cd_client_find_device_by_property,
              cd_client_find_device_by_property_finish,
              CD_DEVICE_METADATA_XRANDR_NAME, connector.c_str ());
  if (!device || !call (device, cd_device_connect, cd_device_connect_finish))
    return {};
  g_autoptr (CdProfile) profile = cd_device_get_default_profile (device);
  if (profile && call (profile, cd_profile_connect, cd_profile_connect_finish))
    if (const char *path = cd_profile_get_filename (profile))
      if (auto bytes = pinned_asset::read (path))
        return monitor_profile (std::move (*bytes));
  return {};
}
#endif

struct published
{
  std::unique_ptr<unsigned char, decltype (&XFree)> bytes{ nullptr, XFree };
  unsigned long size = 0;
#ifdef DT_COLORD
  std::string connector{};
#endif

  monitor_icc
  resolve ([[maybe_unused]] GCancellable *stop) const
  {
#ifdef DT_COLORD
    if (!connector.empty ())
      if (auto profile = _colord (connector, stop))
        return profile;
#endif
    if (!size)
      return {};
    return monitor_profile (pinned_asset ({ bytes.get (), size }));
  }
};

static published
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
  published result;
  result.bytes.reset (bytes);
  if (format == 8 && !rest)
    result.size = items;
  return result;
}

namespace
{
struct monitor_query
{
  GdkSurface *surface;
  report publish;
  display_profile_source source = display_profile_source::all;
  lookup pending{};

  void
  refresh ()
  {
    auto *display = gdk_surface_get_display (surface);
    auto *monitor = gdk_display_get_monitor_at_surface (display, surface);
    published atom;
    if (monitor)
      {
#ifdef DT_COLORD
        if (source != display_profile_source::colord)
          atom = _published (display, _profile_atom (monitor));
        if (source != display_profile_source::xatom)
          if (auto *connector = gdk_monitor_get_connector (monitor))
            atom.connector = connector;
#else
        atom = _published (display, _profile_atom (monitor));
#endif
      }
    pending.start ([atom = std::move (atom)] (GCancellable *stop)
                     { return atom.resolve (stop); }, publish);
  }
};
}

observer
observe_x11 (GdkSurface *surface, report publish)
{
  auto *display = gdk_surface_get_display (surface);
  if (!GDK_IS_X11_DISPLAY (display))
    return {};
  auto query = std::make_unique<monitor_query> (surface, std::move (publish));
  auto *x = gdk_x11_display_get_xdisplay (display);
  const auto root = gdk_x11_display_get_xrootwindow (display);
  XWindowAttributes attributes;
  XGetWindowAttributes (x, root, &attributes);
  XSelectInput (x, root, attributes.your_event_mask | PropertyChangeMask);
  auto events = gtk::connect (
      display, "xevent",
      [owner = query.get (), root] (GdkDisplay *d, XEvent *event)
        {
          // a new primary monitor changes the numbers
          if (event->type == PropertyNotify && event->xproperty.window == root
              && g_str_has_prefix (gdk_x11_get_xatom_name_for_display (
                                       d, event->xproperty.atom),
                                   "_ICC_PROFILE"))
            owner->refresh ();
          return false;
        });
  return [query = std::move (query),
          events = std::move (events)] (display_profile_source source)
    {
      query->source = source;
      query->refresh ();
    };
}
}
