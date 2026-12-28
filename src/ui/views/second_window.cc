/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/workspace.hpp"
#include "ui/views/darkroom.hpp"
#include "ui/views/inspection.hpp"
#include <glib/gi18n.h>

namespace dt
{
void
darkroom::assess_second (bool enabled)
{
  second_assessment = enabled;
  if (second.canvas)
    set_assessment (second.canvas.get (), enabled);
}

void
darkroom::toggle_second ()
{
  if (second.window
      && gtk_widget_get_visible (GTK_WIDGET (second.window.get ())))
    gtk_window_close (second.window.get ());
  else
    {
      if (pin)
        {
          gtk_window_present (second.window.get ());
          request (second);
        }
      else
        show_reference ({});
    }
}

void
darkroom::show_reference (std::optional<edit_session::snapshot> reference,
                          std::shared_ptr<const output_variables> variables)
{
  if (pin)
    toggle_pin ();
  if (reference)
    second.reference.emplace (std::move (*reference), std::move (variables));
  else
    second.reference.reset ();
  if (!second.window)
    {
      second.canvas = nullptr;
      second.window
          = open_window (gtk_window_get_application (primary.window.get ()),
                         _ ("second preview"));
      auto *window = second.window.get ();
      gtk_window_set_transient_for (window, primary.window.get ());
      gtk_window_set_destroy_with_parent (window, true);
      gtk_window_set_hide_on_close (window, true);
      follow_display (second);
      if (host.shortcut)
        bind_input (GTK_WIDGET (window),
                    { .key = host.shortcut, .event = host.shortcut_event });
      if (host.cancel_shortcut)
        links.push_back (
            gtk::connect (window, "notify::is-active",
                          [cancel = host.cancel_shortcut] (GtkWindow *w)
                            {
                              if (!gtk_window_is_active (w))
                                cancel ();
                            }));
      if (host.display_changed)
        links.push_back (
            gtk::connect (window, "notify::visible", host.display_changed));
    }
  gtk_window_set_title (second.window.get (), second.reference
                                                  ? _ ("snapshot")
                                                  : _ ("second preview"));
  gtk_window_present (second.window.get ());
  if (shown && !images.requested ())
    {
      if (!second.canvas)
        bind (second);
      else
        request (second);
    }
}

void
darkroom::second_canvas ()
{
  auto *overlay = GTK_OVERLAY (gtk_overlay_new ());
  gtk_overlay_set_child (overlay, second.canvas.get ());
  auto *button = gtk_toggle_button_new ();
  pin_button = GTK_TOGGLE_BUTTON (button);
  gtk_widget_set_name (button, "dt_window2_pin_button");
  gtk_widget_set_tooltip_text (button, _ ("pin current image"));
  gtk_button_set_icon_name (GTK_BUTTON (button), "view-pin-symbolic");
  gtk_widget_set_valign (button, GTK_ALIGN_START);
  gtk_widget_set_halign (button, GTK_ALIGN_END);
  gtk_widget_set_margin_end (button, 10);
  gtk_widget_set_margin_top (button, 10);
  gtk_overlay_add_overlay (overlay, button);
  gtk_widget_set_visible (button, false);
  auto *motion = gtk_event_controller_motion_new ();
  gtk::on (motion, "enter",
           [button] { gtk_widget_set_visible (button, true); });
  gtk::on (motion, "leave",
           [button] { gtk_widget_set_visible (button, false); });
  gtk_widget_add_controller (GTK_WIDGET (overlay), motion);
  links.push_back (
      gtk::connect (button, "clicked", [this] { toggle_pin (); }));
  gtk_window_set_child (second.window.get (), GTK_WIDGET (overlay));
  set_assessment (second.canvas.get (), second_assessment);
}

void
darkroom::toggle_pin ()
{
  if (!second.window || !second.canvas || !current ())
    return;
  if (pin)
    {
      pin.reset ();
      second.reference.reset ();
      const auto zoom = canvas_magnification (second.canvas.get ());
      second.view.reset ();
      bind (second);
      set_magnification (second.canvas.get (), zoom);
    }
  else
    {
      const auto frame = second.view->accepted ();
      if (frame && second.view->current (frame->id))
        {
          second.reference.emplace (frame->request->closure.root,
                                    frame->request->options.variables);
          pin = frame->request->closure.resources;
        }
    }
  gtk_toggle_button_set_active (pin_button.get (), pinned ());
  gtk_window_set_title (second.window.get (), pinned ()
                                                  ? _ ("pinned second preview")
                                                  : _ ("second preview"));
  if (host.display_changed)
    host.display_changed ();
}
}
