/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <gtk/gtk.h>
#include <string_view>

namespace dt::cases
{
// GTK 4.24.2 on X11 warns even for a plain GtkMenuButton and GtkPopover
// redrawn together (gdk/gdkframetimings.c:475)
inline GLogWriterOutput
popup_log (GLogLevelFlags level, const GLogField *fields, gsize n,
           gpointer data)
{
  if ((level & G_LOG_LEVEL_MASK) == G_LOG_LEVEL_WARNING
      && gtk_get_major_version () == 4 && gtk_get_minor_version () == 24
      && gtk_get_micro_version () == 2)
    {
      auto *display = gdk_display_get_default ();
      if (display
          && std::string_view (G_OBJECT_TYPE_NAME (display))
                 == "GdkX11Display")
        {
          bool warning = false, gdk = false;
          for (gsize i = 0; i < n; ++i)
            if (fields[i].length < 0)
              {
                const auto key = std::string_view (fields[i].key);
                const auto *value
                    = static_cast<const char *> (fields[i].value);
                if (key == "GLIB_DOMAIN")
                  gdk = g_strcmp0 (value, "Gdk") == 0;
                if (key == "MESSAGE")
                  warning = g_strcmp0 (value, "gdk_frame_timings_submitted() "
                                              "called on submitted frame.")
                            == 0;
              }
          if (warning && gdk)
            return G_LOG_WRITER_HANDLED;
        }
    }
  return g_log_writer_default (level, fields, n, data);
}
}
