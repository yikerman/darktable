/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/messages.hpp"
#include "ui/dtgtk/paint.hpp"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/desktop/input.h"
#include "ui/gui/preferences_dialogs.hpp"

#include <algorithm>
#include <glib/gi18n.h>
#include <ranges>
#include <utility>

namespace dt
{
void
message_log::post (std::string text, severity level)
{
  if (text.empty ())
    return;
  g_autofree char *safe = g_utf8_make_valid (text.data (), text.size ());
  const bool added = messages.empty () || messages.back ().text != safe;
  if (added)
    {
      if (messages.size () == 1000)
        messages.erase (messages.begin ());
      messages.push_back (
          { g_get_real_time () / G_USEC_PER_SEC, level, safe });
    }
  if (changed)
    changed (added);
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
// 568e41788a src/dtgtk/paint.c:2542
void
_messages (const paint_context &ctx)
{
  auto *cr = ctx.cr;
  const auto size = .7 * std::min (ctx.width, ctx.height);
  cairo_translate (cr, (ctx.width - size) / 2, (ctx.height - size) / 2);
  cairo_scale (cr, size, size);
  cairo_set_line_width (cr, .05);
  cairo_move_to (cr, 0.15, 0.1);
  cairo_line_to (cr, 0.85, 0.1);
  cairo_curve_to (cr, 0.92, 0.1, 0.95, 0.15, 0.95, 0.22);
  cairo_line_to (cr, 0.95, 0.68);
  cairo_curve_to (cr, 0.95, 0.75, 0.92, 0.8, 0.85, 0.8);
  cairo_line_to (cr, 0.35, 0.8);
  cairo_line_to (cr, 0.15, 1.0);
  cairo_line_to (cr, 0.2, 0.8);
  cairo_line_to (cr, 0.15, 0.8);
  cairo_curve_to (cr, 0.08, 0.8, 0.05, 0.75, 0.05, 0.68);
  cairo_line_to (cr, 0.05, 0.22);
  cairo_curve_to (cr, 0.05, 0.15, 0.08, 0.1, 0.15, 0.1);
  cairo_close_path (cr);
  cairo_stroke (cr);
  cairo_move_to (cr, 0.2, 0.3);
  cairo_line_to (cr, 0.8, 0.3);
  cairo_move_to (cr, 0.2, 0.47);
  cairo_line_to (cr, 0.65, 0.47);
  cairo_move_to (cr, 0.2, 0.64);
  cairo_line_to (cr, 0.7, 0.64);
  cairo_stroke (cr);
}

void
_history (GtkTextView *text, const message_log &log)
{
  std::string lines;
  for (const auto &m : log.history () | std::views::reverse)
    {
      g_autoptr (GDateTime) time = g_date_time_new_from_unix_local (m.time);
      g_autofree char *clock = g_date_time_format (time, "%H:%M:%S");
      lines += "[" + std::string (clock) + "] " + m.text + "\n";
    }
  gtk_text_buffer_set_text (
      gtk_text_view_get_buffer (text),
      lines.empty () ? _ ("no messages") : lines.c_str (), -1);
}

struct bar
{
  message_log &log;
  GtkWidget *row, *button;
  GtkLabel *latest;
  GtkBox *conditions;
  gtk::weak<GtkWidget> badge;
  gtk::weak<GtkTextView> history;
  gtk::source timer{};

  void
  read ()
  {
    _history (history.get (), log);
    gtk_widget_set_visible (badge.get (), false);
  }

  void
  display (bool active)
  {
    gtk_widget_set_visible (button, active);
    gtk_widget_set_visible (
        row, active || gtk_widget_get_first_child (GTK_WIDGET (conditions)));
  }

  void
  refresh (bool added)
  {
    if (added && badge && history)
      {
        if (gtk_widget_get_mapped (GTK_WIDGET (history.get ())))
          read ();
        else
          gtk_widget_set_visible (badge.get (), true);
      }
    if (!log.history ().empty ())
      {
        gtk_label_set_text (latest, log.history ().back ().text.c_str ());
        timer = gtk::after (8000, [this] { display (false); });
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
    display (!log.history ().empty ());
  }
};
}

GtkWidget *
message_bar (message_log &log, GtkBox *footer)
{
  auto *menu = GTK_MENU_BUTTON (gtk_menu_button_new ());
  gtk_widget_set_name (GTK_WIDGET (menu), "log-history");
  gtk_widget_set_tooltip_text (GTK_WIDGET (menu), _ ("view log history"));
  gtk_menu_button_set_has_frame (menu, false);
  auto *overlay = GTK_OVERLAY (gtk_overlay_new ());
  gtk_overlay_set_child (overlay, drawing_area (nullptr, 24, 24, _messages));
  gtk_accessible_update_property (GTK_ACCESSIBLE (menu),
                                  GTK_ACCESSIBLE_PROPERTY_LABEL,
                                  _ ("view log history"), -1);
  auto *badge = gtk_label_new ("●");
  gtk_widget_set_name (badge, "log-history-badge");
  gtk_widget_set_halign (badge, GTK_ALIGN_END);
  gtk_widget_set_valign (badge, GTK_ALIGN_START);
  gtk_widget_set_visible (badge, false);
  gtk_overlay_add_overlay (overlay, badge);
  gtk_menu_button_set_child (menu, GTK_WIDGET (overlay));
  gtk_box_append (footer, GTK_WIDGET (menu));

  auto *popup = GTK_POPOVER (gtk_popover_new ());
  gtk_popover_set_position (popup, GTK_POS_TOP);
  auto *scroll = GTK_SCROLLED_WINDOW (gtk_scrolled_window_new ());
  gtk_widget_set_size_request (GTK_WIDGET (scroll), 700, 200);
  auto *history = GTK_TEXT_VIEW (gtk_text_view_new ());
  gtk_text_view_set_editable (history, false);
  gtk_text_view_set_monospace (history, true);
  gtk_widget_set_name (GTK_WIDGET (history), "log-history-list");
  gtk_scrolled_window_set_child (scroll, GTK_WIDGET (history));
  gtk_popover_set_child (popup, GTK_WIDGET (scroll));
  gtk_menu_button_set_popover (menu, GTK_WIDGET (popup));
  bind_input (GTK_WIDGET (menu),
              { .secondary = [menu, popup] (pointer_sample)
                  {
                    if (gtk_widget_get_visible (GTK_WIDGET (popup)))
                      gtk_menu_button_popdown (menu);
                    else
                      gtk_menu_button_popup (menu);
                  } });

  auto *row = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6));
  auto *button = gtk_button_new ();
  // the row can outlive the log, and the log the row
  auto b = std::make_shared<bar> (
      log, GTK_WIDGET (row), button, GTK_LABEL (gtk_label_new (nullptr)),
      GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6)), badge, history);
  gtk_label_set_ellipsize (b->latest, PANGO_ELLIPSIZE_MIDDLE);
  gtk_label_set_xalign (b->latest, 0);
  gtk_button_set_child (GTK_BUTTON (button), GTK_WIDGET (b->latest));
  gtk_button_set_has_frame (GTK_BUTTON (button), false);
  gtk_widget_set_tooltip_text (button, _ ("messages"));
  gtk_widget_set_hexpand (button, true);
  gtk_box_append (row, button);
  gtk_box_append (row, GTK_WIDGET (b->conditions));
  gtk::on (
      button, "clicked", [&log] (GtkWidget *self)
        { show_messages (GTK_WINDOW (gtk_widget_get_root (self)), log); });
  gtk::on (popup, "show",
           [weak = std::weak_ptr (b)]
             {
               if (const auto shown = weak.lock ())
                 shown->read ();
             });
  log.changed = [weak = std::weak_ptr (b)] (bool added)
    {
      if (const auto shown = weak.lock ())
        shown->refresh (added);
    };
  b->refresh (!log.history ().empty ());
  gtk::attach<std::shared_ptr<bar>> (row, std::move (b));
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
  _history (text, log);
  gtk_box_append (dialog.body, GTK_WIDGET (text));
  gtk_button_set_label (
      GTK_BUTTON (gtk_widget_get_first_child (GTK_WIDGET (dialog.buttons))),
      _ ("close"));
  gtk_window_present (dialog.window);
}
}
