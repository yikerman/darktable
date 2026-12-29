/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "tests/unit/DESK/desktop.h"

#include <cstring>
#include <source_location>
#include <string_view>

namespace dt::cases
{
inline void
check (bool ok, std::source_location site = std::source_location::current ())
{
  if (!ok)
    g_error ("failed at %s:%u", site.file_name (), site.line ());
}

inline void
wait (auto ready, double seconds = 5,
      std::source_location site = std::source_location::current ())
{
  const auto deadline
      = g_get_monotonic_time () + std::int64_t (seconds * G_TIME_SPAN_SECOND);
  while (!ready () && g_get_monotonic_time () < deadline)
    {
      while (g_main_context_iteration (nullptr, false))
        {
        }
      g_usleep (1000);
    }
  check (ready (), site);
}

inline void
run_for (double seconds)
{
  const auto end
      = g_get_monotonic_time () + std::int64_t (seconds * G_TIME_SPAN_SECOND);
  wait ([&] { return g_get_monotonic_time () >= end; }, seconds + 1);
}

inline GtkWidget *
find (GtkWidget *root, const auto &match)
{
  if (match (root))
    return root;
  for (auto *child = gtk_widget_get_first_child (root); child;
       child = gtk_widget_get_next_sibling (child))
    if (auto *found = find (child, match))
      return found;
  return nullptr;
}

inline GtkWidget *
button (GtkWidget *root, const char *label)
{
  return find (root,
               [&] (GtkWidget *w)
                 {
                   return GTK_IS_BUTTON (w) && gtk_widget_get_mapped (w)
                          && !g_strcmp0 (
                              label, gtk_button_get_label (GTK_BUTTON (w)));
                 });
}

inline void
click (GtkWidget *root, const char *label,
       std::source_location site = std::source_location::current ())
{
  auto *found = button (root, label);
  check (found, site);
  g_signal_emit_by_name (found, "clicked");
}

inline GtkWindow *
window (const char *title)
{
  auto *windows = gtk_window_get_toplevels ();
  for (guint i = 0; i < g_list_model_get_n_items (windows); ++i)
    {
      g_autoptr (GtkWindow) w
          = GTK_WINDOW (g_list_model_get_item (windows, i));
      if (gtk_widget_get_mapped (GTK_WIDGET (w))
          && !g_strcmp0 (title, gtk_window_get_title (w)))
        return w;
    }
  return nullptr;
}

inline void
send (const std::string &events)
{
  int status;
  const auto command
      = "xdotool search --onlyvisible --name ^darktable$ " + events;
  if (!g_spawn_command_line_sync (command.c_str (), nullptr, nullptr, &status,
                                  nullptr)
      || status)
    g_error ("could not replay %s", events.c_str ());
}

inline GtkWidget *
shortcut_feedback (desk &d, std::string_view text)
{
  return find (
      GTK_WIDGET (d.window ()),
      [&] (GtkWidget *w)
        {
          return GTK_IS_LABEL (w) && gtk_widget_get_mapped (w)
                 && !g_strcmp0 (gtk_widget_get_name (w), "shortcut-feedback")
                 && std::string_view (gtk_label_get_text (GTK_LABEL (w)))
                        .contains (text);
        });
}

inline bool
posted (desk &d, const std::string &text)
{
  return std::ranges::any_of (d.messages ().history (), [&] (const auto &m)
                                { return m.text.find (text) != m.text.npos; });
}
}
