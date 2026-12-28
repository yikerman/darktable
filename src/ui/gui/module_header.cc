/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/module_header.hpp"
#include "ui/gui/desktop/input.h"

namespace dt
{
module_header
add_module_header (GtkWidget *heading, GtkWidget *menu,
                   std::function<void ()> instances,
                   std::function<void ()> reset,
                   std::function<void ()> automatic,
                   std::function<void ()> rename,
                   std::function<void (std::string)> accept)
{
  auto *header = GTK_BOX (gtk_widget_get_parent (heading));
  auto *next = heading;
  const auto add = [&] (GtkWidget *w)
    {
      gtk_box_insert_child_after (header, w, next);
      next = w;
      return w;
    };
  auto *entry = add (gtk_entry_new ());
  gtk_editable_set_width_chars (GTK_EDITABLE (entry), 0);
  gtk_entry_set_max_length (GTK_ENTRY (entry), 127);
  gtk_widget_set_hexpand (entry, true);
  gtk_widget_set_visible (entry, false);
  gtk_widget_set_name (entry, "instance-name");
  auto *warning
      = add (gtk_image_new_from_icon_name ("dialog-warning-symbolic"));
  auto *mask = add (gtk_image_new_from_icon_name ("view-reveal-symbolic"));
  gtk_widget_set_tooltip_text (mask, _ ("mask applied"));
  auto *multi = add (gtk_button_new_from_icon_name ("edit-copy-symbolic"));
  gtk_widget_set_tooltip_text (multi, _ ("multiple instances actions"));
  auto *defaults = add (gtk_button_new_from_icon_name ("edit-undo-symbolic"));
  gtk_widget_set_tooltip_text (
      defaults,
      _ ("reset parameters\nctrl+click to reapply any automatic presets"));
  gtk_widget_set_tooltip_text (menu, _ ("presets"));
  gtk::on (multi, "clicked", std::move (instances));
  gtk::on (defaults, "clicked", std::move (reset));
  bind_input (
      defaults,
      { .capture = true,
        .event = [automatic] (GdkEvent *event)
          {
            if (gdk_event_get_event_type (event) != GDK_BUTTON_PRESS
                || !(gdk_event_get_modifier_state (event) & GDK_CONTROL_MASK))
              return false;
            automatic ();
            return true;
          } });
  bind_input (heading,
              { .secondary =
                    [weak = gtk::weak (menu)] (pointer_sample)
                  {
                    if (weak)
                      gtk_widget_activate (weak.get ());
                  },
                .capture = true,
                .event =
                    [rename] (GdkEvent *event)
                  {
                    if (gdk_event_get_event_type (event) != GDK_BUTTON_PRESS
                        || gdk_button_event_get_button (event)
                               != GDK_BUTTON_PRIMARY)
                      return false;
                    auto mods = gdk_event_get_modifier_state (event)
                                & gtk_accelerator_get_default_mod_mask ();
                    if (mods != GDK_ALT_MASK && mods != GDK_CONTROL_MASK)
                      return false;
                    rename ();
                    return true;
                  } });
  const auto finish
      = [heading = gtk::weak (heading), entry, accept] (bool save)
    {
      if (!heading || !gtk_widget_get_visible (entry))
        return;
      const std::string text = gtk_editable_get_text (GTK_EDITABLE (entry));
      gtk_widget_set_visible (entry, false);
      gtk_widget_set_visible (heading.get (), true);
      if (save)
        accept (text);
    };
  auto *focus = gtk_event_controller_focus_new ();
  gtk::on (focus, "leave", [finish] { finish (true); });
  gtk_widget_add_controller (entry, focus);
  gtk::on (entry, "activate", [finish] { finish (true); });
  bind_input (entry, { .key =
                           [finish] (guint key, GdkModifierType)
                         {
                           if (key != GDK_KEY_Escape)
                             return false;
                           finish (false);
                           return true;
                         },
                       .capture = true });
  return { heading, menu, multi, defaults, mask, warning, entry };
}

void
module_header::rename (const std::string &name) const
{
  gtk_editable_set_text (GTK_EDITABLE (entry), name.c_str ());
  gtk_widget_set_visible (heading, false);
  gtk_widget_set_visible (entry, true);
  gtk_widget_grab_focus (entry);
  gtk_editable_select_region (GTK_EDITABLE (entry), 0, -1);
}

void
module_header::update (const std::string &name, bool masked,
                       const char *notice) const
{
  auto *label = GTK_LABEL (gtk_button_get_child (GTK_BUTTON (heading)));
  if (name != gtk_label_get_text (label))
    {
      gtk_label_set_text (label, name.c_str ());
      gtk_widget_set_tooltip_text (heading, name.c_str ());
    }
  gtk_widget_set_visible (mask, masked);
  gtk_widget_set_visible (warning, notice != nullptr);
  if (notice)
    gtk_widget_set_tooltip_text (warning, notice);
}

void
scroll_to_header (GtkWidget *heading)
{
  gtk::each_frame (
      heading,
      [heading, settled = false] () mutable
        {
          auto *scroll
              = gtk_widget_get_ancestor (heading, GTK_TYPE_SCROLLED_WINDOW);
          graphene_rect_t bounds;
          if (!scroll
              || !gtk_widget_compute_bounds (
                  heading,
                  gtk_widget_get_first_child (gtk_scrolled_window_get_child (
                      GTK_SCROLLED_WINDOW (scroll))),
                  &bounds))
            return false;
          auto *position = gtk_scrolled_window_get_vadjustment (
              GTK_SCROLLED_WINDOW (scroll));
          gtk_adjustment_set_value (position, bounds.origin.y);
          return !std::exchange (settled, true);
        });
}
}
