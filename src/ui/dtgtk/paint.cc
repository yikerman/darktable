/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/dtgtk/paint.hpp"
#include "ui/gtk_ffi.hpp"

#include <utility>

namespace dt
{
static void
_draw (GtkDrawingArea *area, cairo_t *cr, int width, int height,
       const painter &draw)
{
  GtkWidget *widget = GTK_WIDGET (area);
  GtkWidget *parent = gtk_widget_get_parent (widget);
  GtkWidget *control = GTK_IS_BUTTON (parent) ? parent : widget;
  GdkRGBA color;
  gtk_widget_get_color (widget, &color);

  cairo_save (cr);
  cairo_rectangle (cr, 0, 0, width, height);
  cairo_clip (cr);
  gdk_cairo_set_source_rgba (cr, &color);
  draw ({ cr, width, height, gtk_widget_get_scale_factor (widget), color,
          gtk_widget_get_state_flags (control) });
  cairo_restore (cr);
}

GtkWidget *
drawing_area (const char *label, int width, int height, painter draw,
              GtkAccessibleRole role)
{
  if (!label)
    role = GTK_ACCESSIBLE_ROLE_PRESENTATION;
  auto *area = GTK_DRAWING_AREA (g_object_new (
      GTK_TYPE_DRAWING_AREA, "accessible-role", role, "content-width", width,
      "content-height", height, nullptr));
  if (label)
    gtk_accessible_update_property (GTK_ACCESSIBLE (area),
                                    GTK_ACCESSIBLE_PROPERTY_LABEL, label, -1);
  gtk::draw (area, [draw = std::move (draw)] (GtkDrawingArea *self,
                                              cairo_t *cr, int w, int h)
               { _draw (self, cr, w, h, draw); });
  return GTK_WIDGET (area);
}

static GtkWidget *
_button (GtkWidget *button, const char *label, painter draw)
{
  GtkWidget *icon = drawing_area (nullptr, 16, 16, std::move (draw));
  gtk_widget_set_can_target (icon, false);
  gtk_button_set_child (GTK_BUTTON (button), icon);
  gtk_widget_add_css_class (button, "image-button");
  gtk_widget_set_tooltip_text (button, label);
  gtk_accessible_update_property (GTK_ACCESSIBLE (button),
                                  GTK_ACCESSIBLE_PROPERTY_LABEL, label, -1);
  gtk::on (button, "state-flags-changed",
           [icon = gtk::weak (icon)]
             {
               if (icon)
                 gtk_widget_queue_draw (icon.get ());
             });
  return button;
}

GtkWidget *
icon_button (const char *label, painter draw)
{
  return _button (gtk_button_new (), label, std::move (draw));
}

GtkWidget *
toggle_button (const char *label, painter draw)
{
  return _button (gtk_toggle_button_new (), label, std::move (draw));
}
}
