/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <fcntl.h>
#include <gio/gio.h>
#include <gio/gunixfdlist.h>
#include <gtk/gtk.h>
#include <unistd.h>

#include <array>
#include <cstdint>
#include <source_location>
#include <string>
#include <vector>

namespace dt::cases
{
inline void
check (bool ok, std::source_location site = std::source_location::current ())
{
  if (!ok)
    g_error ("failed at %s:%u", site.file_name (), site.line ());
}

inline void
wait (auto ready, std::source_location site = std::source_location::current ())
{
  const auto deadline = g_get_monotonic_time () + 8 * G_TIME_SPAN_SECOND;
  while (!ready ())
    {
      if (g_get_monotonic_time () > deadline)
        g_error ("timed out at %s:%u", site.file_name (), site.line ());
      while (g_main_context_iteration (nullptr, false))
        {
        }
      g_usleep (1000);
    }
}

inline void
pause (int ms)
{
  const auto until = g_get_monotonic_time () + ms * 1000;
  wait ([&] { return g_get_monotonic_time () > until; });
}

inline void
run (const std::string &command)
{
  int status = 0;
  check (g_spawn_command_line_sync (command.c_str (), nullptr, nullptr,
                                    &status, nullptr)
         && !status);
}

inline GdkMonitor *
monitor (const char *connector)
{
  auto *list = gdk_display_get_monitors (gdk_display_get_default ());
  for (guint i = 0; i < g_list_model_get_n_items (list); ++i)
    {
      g_autoptr (GdkMonitor) m = GDK_MONITOR (g_list_model_get_item (list, i));
      if (!g_strcmp0 (gdk_monitor_get_connector (m), connector))
        return m;
    }
  return nullptr;
}

// the codes KWin sends to one of its monitors, in device pixels
struct screenshot
{
  int width = 0, height = 0;
  bool bgr = false;
  std::vector<std::uint8_t> bytes;

  explicit screenshot (const char *connector)
  {
    g_autoptr (GDBusConnection) bus
        = g_bus_get_sync (G_BUS_TYPE_SESSION, nullptr, nullptr);
    int ends[2];
    check (!pipe2 (ends, O_CLOEXEC));
    g_autoptr (GUnixFDList) files = g_unix_fd_list_new ();
    const int handle = g_unix_fd_list_append (files, ends[1], nullptr);
    GVariantBuilder options;
    g_variant_builder_init (&options, G_VARIANT_TYPE_VARDICT);
    g_variant_builder_add (&options, "{sv}", "native-resolution",
                           g_variant_new_boolean (true));
    g_variant_builder_add (&options, "{sv}", "hide-caller-windows",
                           g_variant_new_boolean (false));
    // KWin waits for the next frame of the clients, this one included
    g_autoptr (GAsyncResult) done = nullptr;
    g_dbus_connection_call_with_unix_fd_list (
        bus, "org.kde.KWin", "/org/kde/KWin/ScreenShot2",
        "org.kde.KWin.ScreenShot2", "CaptureScreen",
        g_variant_new ("(sa{sv}h)", connector, &options, handle),
        G_VARIANT_TYPE ("(a{sv})"), G_DBUS_CALL_FLAGS_NONE, 5000, files,
        nullptr,
        [] (GObject *, GAsyncResult *result, gpointer slot)
          {
            *static_cast<GAsyncResult **> (slot)
                = G_ASYNC_RESULT (g_object_ref (result));
          },
        &done);
    wait ([&] { return done != nullptr; });
    GError *error = nullptr;
    g_autoptr (GVariant) reply
        = g_dbus_connection_call_with_unix_fd_list_finish (bus, nullptr, done,
                                                           &error);
    if (!reply)
      g_error ("%s", error->message);
    close (ends[1]);
    g_clear_object (&files);
    g_autoptr (GVariant) facts = g_variant_get_child_value (reply, 0);
    guint w = 0, h = 0, stride = 0, format = 0;
    check (g_variant_lookup (facts, "width", "u", &w)
           && g_variant_lookup (facts, "height", "u", &h)
           && g_variant_lookup (facts, "stride", "u", &stride)
           && g_variant_lookup (facts, "format", "u", &format));
    bgr = format >= 4 && format <= 6; // QImage's ARGB32 and RGBA8888 families
    check ((bgr || (format >= 16 && format <= 18)) && stride == w * 4);
    width = w;
    height = h;
    bytes.resize (stride * h);
    std::size_t have = 0;
    while (have < bytes.size ())
      {
        const auto n
            = read (ends[0], bytes.data () + have, bytes.size () - have);
        check (n > 0);
        have += n;
      }
    close (ends[0]);
  }

  std::array<int, 3>
  at (int x, int y) const
  {
    const auto *p = &bytes.at ((std::size_t (y) * width + x) * 4);
    return { p[bgr ? 2 : 0], p[1], p[bgr ? 0 : 2] };
  }
};
}
