/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/module_header.hpp"
#include "ui/dtgtk/paint.hpp"
#include "ui/gui/desktop/input.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace dt
{
namespace
{
struct button_visibility
{
  std::vector<GtkWidget *> buttons;
  GtkWidget *heading;
  int mode = 0;
  bool over = false;
  gtk::source resize{};
  int button_width = 1;

  void
  update ()
  {
    if (!gtk_widget_get_visible (heading))
      {
        for (auto *w : buttons)
          gtk_widget_set_visible (w, false);
        return;
      }
    const int width = gtk_widget_get_width (gtk_widget_get_parent (heading));
    double space = 0;
    if (mode >= 5 && !over)
      {
        int name = 0;
        gtk_widget_measure (heading, GTK_ORIENTATION_HORIZONTAL, -1, nullptr,
                            &name, nullptr, nullptr);
        space = gtk_widget_get_width (heading) - name;
        for (auto *w : buttons)
          if (gtk_widget_get_visible (w))
            {
              int minimum = 0;
              gtk_widget_measure (w, GTK_ORIENTATION_HORIZONTAL, -1, &minimum,
                                  nullptr, nullptr, nullptr);
              button_width = std::max (minimum, button_width);
              space += minimum;
            }
      }
    for (auto *w : buttons)
      {
        double alpha = 1;
        if (!over)
          switch (mode)
            {
            case 1:
              alpha = 0;
              break;
            case 2:
              alpha = .3;
              break;
            case 3:
              alpha = width >= 250 ? 1 : 0;
              break;
            case 4:
              alpha = (width - 250) / 100.;
              break;
            case 5:
              alpha = space >= buttons.size () * button_width ? 1 : 0;
              break;
            case 6:
              alpha = space / (buttons.size () * button_width);
              break;
            case 7:
              alpha = space / button_width;
              space -= button_width;
              break;
            }
        gtk_widget_set_visible (w, alpha > 0);
        gtk_widget_set_opacity (w, std::clamp (alpha, 0., 1.));
      }
  }
};
}

int
preset_scroll::step (double dx, double dy, bool smooth, gint64 now)
{
  const int delta = int (std::abs (dx) > std::abs (dy) ? dx : dy);
  // a swipe can rebound briefly on release. reversing a wheel is deliberate
  if (!delta
      || (smooth && previous && (delta > 0) != (previous > 0)
          && now - last < 250 * G_TIME_SPAN_MILLISECOND))
    return 0;
  last = now;
  return previous = delta;
}

void
bind_preset_button (GtkWidget *button, std::function<void (int)> select)
{
  gtk::on (button, "clicked", [select] { select (0); });
  bind_input (button,
              { .secondary
                = [button] (pointer_sample) { gtk_widget_activate (button); },
                .scroll =
                    [select = std::move (select), wheel = preset_scroll{}] (
                        pointer_sample p, double dx, double dy) mutable
                  {
                    if (const auto delta = wheel.step (
                            dx, dy, p.smooth, g_get_monotonic_time ()))
                      select (delta);
                    return true;
                  },
                .discrete = true });
}

GtkWidget *
add_module_header_buttons (GtkWidget *heading, GtkWidget *menu,
                           std::function<void ()> reset, GtkWidget *multi,
                           std::function<void ()> automatic)
{
  auto *header = GTK_BOX (gtk_widget_get_parent (heading));
  auto *defaults = icon_button (
      automatic
          ? _ ("reset parameters\nctrl+click to reapply any automatic presets")
          : _ ("reset parameters"),
      paint_reset);
  gtk_box_insert_child_after (header, defaults, multi ? multi : heading);
  gtk_widget_set_tooltip_text (menu, _ ("presets"));
  std::vector buttons{ menu, defaults };
  if (multi)
    buttons.push_back (multi);
  auto &visibility
      = gtk::attach<button_visibility> (header, std::move (buttons), heading);
  auto *watch = gtk_event_controller_motion_new ();
  gtk::on (watch, "enter",
           [&visibility]
             {
               visibility.over = true;
               visibility.update ();
             });
  gtk::on (watch, "leave",
           [&visibility]
             {
               visibility.over = false;
               visibility.update ();
             });
  gtk_widget_add_controller (GTK_WIDGET (header), watch);
  auto *size = gtk_drawing_area_new ();
  gtk_widget_set_can_target (size, false);
  auto *overlay = GTK_OVERLAY (gtk_overlay_new ());
  auto child = gtk::hold (gtk_button_get_child (GTK_BUTTON (heading)));
  gtk_button_set_child (GTK_BUTTON (heading), GTK_WIDGET (overlay));
  gtk_overlay_set_child (overlay, child.get ());
  gtk_overlay_add_overlay (overlay, size);
  gtk::on (size, "resize",
           [parent = gtk::weak (header)]
             {
               if (parent)
                 {
                   auto *state
                       = gtk::attached<button_visibility> (parent.get ());
                   if (state->mode >= 3)
                     state->resize = gtk::idle ([state] { state->update (); });
                 }
             });
  gtk::on (defaults, "clicked", std::move (reset));
  if (automatic)
    bind_input (defaults,
                { .capture = true,
                  .event = [automatic] (GdkEvent *event)
                    {
                      if (gdk_event_get_event_type (event) != GDK_BUTTON_PRESS
                          || !(gdk_event_get_modifier_state (event)
                               & GDK_CONTROL_MASK))
                        return false;
                      automatic ();
                      return true;
                    } });
  return defaults;
}

void
update_module_header_buttons (GtkWidget *heading, int buttons)
{
  auto *state
      = gtk::attached<button_visibility> (gtk_widget_get_parent (heading));
  if (std::exchange (state->mode, buttons) != buttons)
    state->update ();
}

module_header
add_module_header (GtkWidget *heading, GtkWidget *menu, const char *title,
                   std::function<void ()> secondary,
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
  auto caption = gtk::hold (gtk_button_get_child (GTK_BUTTON (heading)));
  auto *labels = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 3));
  gtk_button_set_child (GTK_BUTTON (heading), GTK_WIDGET (labels));
  auto *operation_title = GTK_LABEL (caption.get ());
  gtk_label_set_text (operation_title, title);
  gtk_widget_set_valign (caption.get (), GTK_ALIGN_BASELINE_CENTER);
  gtk_box_append (labels, caption.get ());
  auto *alias = GTK_LABEL (gtk_label_new (nullptr));
  gtk_widget_add_css_class (GTK_WIDGET (alias), "operation-alias");
  gtk_label_set_ellipsize (alias, PANGO_ELLIPSIZE_MIDDLE);
  gtk_label_set_xalign (alias, 0);
  gtk_widget_set_valign (GTK_WIDGET (alias), GTK_ALIGN_BASELINE_CENTER);
  gtk_box_append (labels, GTK_WIDGET (alias));
  gtk_widget_set_visible (GTK_WIDGET (alias), false);
  auto *editor = add (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4));
  auto *operation = gtk_label_new (title);
  gtk_label_set_ellipsize (GTK_LABEL (operation), PANGO_ELLIPSIZE_END);
  gtk_label_set_max_width_chars (GTK_LABEL (operation), 17);
  auto *entry = gtk_entry_new ();
  gtk_box_append (GTK_BOX (editor), operation);
  gtk_box_append (GTK_BOX (editor), entry);
  gtk_editable_set_width_chars (GTK_EDITABLE (entry), 0);
  gtk_entry_set_max_length (GTK_ENTRY (entry), 127);
  gtk_widget_set_hexpand (entry, true);
  gtk_widget_set_visible (editor, false);
  gtk_widget_set_name (entry, "instance-name");
  auto *warning
      = add (gtk_image_new_from_icon_name ("dialog-warning-symbolic"));
  auto *multi
      = add (icon_button (_ ("multiple instance actions"), paint_instances));
  auto *defaults = add_module_header_buttons (heading, menu, std::move (reset),
                                              multi, std::move (automatic));
  gtk_widget_set_tooltip_text (heading, title);
  gtk_accessible_update_property (GTK_ACCESSIBLE (heading),
                                  GTK_ACCESSIBLE_PROPERTY_LABEL, title, -1);
  gtk::on (multi, "clicked", std::move (instances));
  auto &shift = gtk::attach<bool> (heading);
  bind_input (
      heading,
      { .secondary = [secondary = std::move (secondary)] (pointer_sample)
          { secondary (); },
        .capture = true,
        .event =
            [rename, &shift] (GdkEvent *event)
          {
            if (gdk_event_get_event_type (event) != GDK_BUTTON_PRESS
                || gdk_button_event_get_button (event) != GDK_BUTTON_PRIMARY)
              return false;
            auto mods = gdk_event_get_modifier_state (event)
                        & gtk_accelerator_get_default_mod_mask ();
            shift = mods == GDK_SHIFT_MASK;
            if (mods != GDK_ALT_MASK && mods != GDK_CONTROL_MASK)
              return false;
            rename ();
            return true;
          } });
  const auto finish
      = [heading = gtk::weak (heading), entry, accept] (bool save)
    {
      auto *box = gtk_widget_get_parent (entry);
      if (!heading || !box || !gtk_widget_get_visible (box))
        return;
      const std::string text = gtk_editable_get_text (GTK_EDITABLE (entry));
      gtk_widget_set_visible (box, false);
      gtk_widget_set_visible (heading.get (), true);
      gtk::attached<button_visibility> (gtk_widget_get_parent (heading.get ()))
          ->update ();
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
  return { heading, menu,  multi,           defaults,
           warning, entry, operation_title, alias };
}

bool
module_header::reverse_single () const
{
  return std::exchange (*gtk::attached<bool> (heading), false);
}

void
module_header::rename (const std::string &name) const
{
  gtk_editable_set_text (GTK_EDITABLE (entry), name.c_str ());
  gtk_widget_set_visible (heading, false);
  gtk::attached<button_visibility> (gtk_widget_get_parent (heading))
      ->update ();
  gtk_widget_set_visible (gtk_widget_get_parent (entry), true);
  gtk_widget_grab_focus (entry);
  gtk_editable_select_region (GTK_EDITABLE (entry), 0, -1);
}

void
module_header::update (const char *instance, GtkWidget *enabled,
                       const char *notice, int buttons) const
{
  const auto text = *instance ? std::string ("\u2022 ") + instance : "";
  if (text != gtk_label_get_text (alias))
    {
      std::string name = gtk_label_get_text (title);
      if (*instance)
        name.append (" - ").append (instance);
      gtk_label_set_text (alias, text.c_str ());
      gtk_widget_set_visible (GTK_WIDGET (alias), *instance != 0);
      gtk_widget_set_tooltip_text (heading, name.c_str ());
      gtk_accessible_update_property (GTK_ACCESSIBLE (heading),
                                      GTK_ACCESSIBLE_PROPERTY_LABEL,
                                      name.c_str (), -1);
      const auto description = name + " - " + _ ("enabled");
      gtk_accessible_update_property (GTK_ACCESSIBLE (enabled),
                                      GTK_ACCESSIBLE_PROPERTY_LABEL,
                                      description.c_str (), -1);
    }
  update_module_header_buttons (heading, buttons);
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
          if (!gtk_toggle_button_get_active (GTK_TOGGLE_BUTTON (heading)))
            return false;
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
