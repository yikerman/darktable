/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/messages.hpp"
#include "ui/gui/preferences_dialogs.hpp"

#include <glib/gi18n.h>
#include <utility>

namespace dt
{
void
message_log::post (std::string text, severity level)
{
  if (text.empty ())
    return;
  g_autofree char *safe = g_utf8_make_valid (text.data (), text.size ());
  if (messages.size () == 1000)
    messages.erase (messages.begin (), messages.begin () + 100);
  messages.push_back ({ g_get_real_time () / G_USEC_PER_SEC, level, safe });
  if (changed)
    changed ();
}

void
message_log::set_condition (const std::string &name, condition state)
{
  const auto it = standing.find (name);
  if (it == standing.end () ? state.text.empty ()
                            : it->second.text == state.text)
    return;
  if (state.text.empty ())
    {
      standing.erase (it);
      post (name + " - " + _ ("resolved"));
      return;
    }
  auto text = state.text;
  standing.insert_or_assign (name, std::move (state));
  post (std::move (text), severity::error);
}

namespace
{
struct bar
{
  message_log &log;
  GtkLabel *latest;
  GtkBox *conditions;
  guint timer = 0;

  void
  fade ()
  {
    if (timer)
      g_source_remove (timer);
    timer = g_timeout_add_seconds_once (
        8,
        [] (gpointer data)
          {
            auto *b = static_cast<bar *> (data);
            b->timer = 0;
            gtk_label_set_text (b->latest, "");
          },
        this);
  }

  void
  refresh ()
  {
    if (!log.history ().empty ())
      {
        gtk_label_set_text (latest, log.history ().back ().text.c_str ());
        fade ();
      }
    while (auto *child = gtk_widget_get_first_child (GTK_WIDGET (conditions)))
      gtk_box_remove (conditions, child);
    for (const auto &[name, state] : log.conditions ())
      {
        auto *label = gtk_label_new (state.text.c_str ());
        gtk_label_set_ellipsize (GTK_LABEL (label), PANGO_ELLIPSIZE_MIDDLE);
        gtk_label_set_max_width_chars (GTK_LABEL (label), 60);
        gtk_widget_set_tooltip_text (label, state.text.c_str ());
        gtk_widget_add_css_class (label, "error");
        gtk_box_append (conditions, label);
        if (state.resolve)
          files::button (conditions, state.answer.c_str (), state.resolve);
      }
  }
};
}

GtkWidget *
message_bar (message_log &log)
{
  auto *row = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6));
  auto *button = gtk_button_new ();
  auto *b = new bar{ log, GTK_LABEL (gtk_label_new (nullptr)),
                     GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6)) };
  gtk_label_set_ellipsize (b->latest, PANGO_ELLIPSIZE_MIDDLE);
  gtk_label_set_xalign (b->latest, 0);
  gtk_button_set_child (GTK_BUTTON (button), GTK_WIDGET (b->latest));
  gtk_button_set_has_frame (GTK_BUTTON (button), false);
  gtk_widget_set_tooltip_text (button, _ ("messages"));
  gtk_widget_set_hexpand (button, true);
  gtk_box_append (row, button);
  gtk_box_append (row, GTK_WIDGET (b->conditions));
  g_signal_connect (button, "clicked",
                    G_CALLBACK (+[] (GtkButton *button, message_log *log)
                                  {
                                    show_messages (
                                        GTK_WINDOW (gtk_widget_get_root (
                                            GTK_WIDGET (button))),
                                        *log);
                                  }),
                    &log);
  log.changed = [b] { b->refresh (); };
  g_signal_connect (row, "destroy",
                    G_CALLBACK (+[] (GtkWidget *, bar *shown)
                                  {
                                    shown->log.changed = {};
                                    if (shown->timer)
                                      g_source_remove (shown->timer);
                                    delete shown;
                                  }),
                    b);
  b->refresh ();
  return GTK_WIDGET (row);
}

void
show_messages (GtkWindow *parent, const message_log &log)
{
  files::form dialog (parent, _ ("messages"));
  auto *text = GTK_TEXT_VIEW (gtk_text_view_new ());
  gtk_text_view_set_editable (text, false);
  gtk_text_view_set_wrap_mode (text, GTK_WRAP_WORD_CHAR);
  gtk_widget_set_vexpand (GTK_WIDGET (text), true);
  std::string lines;
  for (const auto &m : log.history ())
    {
      g_autoptr (GDateTime) time = g_date_time_new_from_unix_local (m.time);
      g_autofree char *clock = g_date_time_format (time, "%H:%M:%S");
      lines += std::string (clock) + "  " + m.text + "\n";
    }
  gtk_text_buffer_set_text (
      gtk_text_view_get_buffer (text),
      lines.empty () ? _ ("no messages") : lines.c_str (), -1);
  gtk_box_append (dialog.body, GTK_WIDGET (text));
  gtk_button_set_label (
      GTK_BUTTON (gtk_widget_get_first_child (GTK_WIDGET (dialog.buttons))),
      _ ("close"));
  gtk_window_present (dialog.window);
}
}
