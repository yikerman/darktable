/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/DESK/steps.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"

#include <format>

using namespace dt;
using namespace dt::cases;

int
main ()
{
  profile paths;
  g_set_prgname ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.history", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  g_log_set_writer_func (popup_log, nullptr, nullptr);
  desktop d (app, paths.database);
  wait (
      [&]
        {
          return !d.busy ()
                 && gtk_widget_get_mapped (GTK_WIDGET (d.window ()));
        });
  const auto named = [&] (const char *name)
    {
      return find (GTK_WIDGET (d.window ()), [name] (GtkWidget *w)
                     { return !g_strcmp0 (gtk_widget_get_name (w), name); });
    };
  auto *button = named ("log-history");
  auto *badge = named ("log-history-badge");
  check (button && badge && gtk_widget_get_mapped (button));
  auto *popup = gtk_menu_button_get_popover (GTK_MENU_BUTTON (button));
  d.report ("first");
  d.report ("second");
  check (gtk_widget_get_visible (badge));
  gtk_test_widget_wait_for_draw (button);
  graphene_rect_t bounds;
  check (
      gtk_widget_compute_bounds (button, GTK_WIDGET (d.window ()), &bounds));
  const auto scale = gtk_widget_get_scale_factor (button);
  const auto click_history = [&] (int number)
    {
      send (std::format (
          "windowfocus --sync mousemove --window %1 {} {} click {}",
          int ((bounds.origin.x + bounds.size.width * .5) * scale),
          int ((bounds.origin.y + bounds.size.height * .5) * scale), number));
    };
  click_history (1);
  wait ([&] { return gtk_widget_get_mapped (GTK_WIDGET (popup)); });
  check (!gtk_widget_get_visible (badge));
  const auto content = [&]
    {
      auto *view = find (GTK_WIDGET (popup),
                         [] (GtkWidget *w) { return GTK_IS_TEXT_VIEW (w); });
      check (view && !gtk_text_view_get_editable (GTK_TEXT_VIEW (view)));
      auto *buffer = gtk_text_view_get_buffer (GTK_TEXT_VIEW (view));
      GtkTextIter start, end;
      gtk_text_buffer_get_bounds (buffer, &start, &end);
      g_autofree char *text
          = gtk_text_buffer_get_text (buffer, &start, &end, false);
      return std::string (text);
    };
  const auto initial = content ();
  check (initial.contains ("first")
         && initial.find ("second") < initial.find ("first"));
  d.report ("third");
  check (content ().find ("third") < content ().find ("second"));
  check (!gtk_widget_get_visible (badge));
  gtk_menu_button_popdown (GTK_MENU_BUTTON (button));
  wait ([&] { return !gtk_widget_get_visible (GTK_WIDGET (popup)); });
  click_history (3);
  wait ([&] { return gtk_widget_get_mapped (GTK_WIDGET (popup)); });
  send ("key Escape");
  wait ([&] { return !gtk_widget_get_visible (GTK_WIDGET (popup)); });
  const auto size = d.messages ().history ().size ();
  d.report ("third");
  check (d.messages ().history ().size () == size
         && !gtk_widget_get_visible (badge));
  d.report ("first");
  check (gtk_widget_get_visible (badge)
         && d.messages ().history ().size () == size + 1);
  d.close ();
  wait ([&] { return !d.window (); });
  message_log log;
  for (int i = 0; i <= 1000; ++i)
    log.post (std::to_string (i));
  check (log.history ().size () == 1000
         && log.history ().front ().text == "1");
}
