/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ui/gtk_ffi.hpp"
#include "ui/gui/desktop/input.h"
#include "ui/panels/operation_gui.hpp"

#include <glib/gi18n.h>

namespace dt
{
struct alignment_grid
{
  GtkWidget *label = gtk_label_new (_ ("alignment"));
  std::array<GtkToggleButton *, 9> buttons{};
  gtk::connections links{};

  void
  unbind ()
  {
    unbind_input (label);
    links.clear ();
  }

  void
  select (int anchor) const
  {
    gtk_toggle_button_set_active (buttons[anchor], true);
  }

  void
  build (const panel_content &panel, GtkWidget *source,
         const std::function<void (int)> &align)
  {
    auto *box = GTK_BOX (panel.widget);
    gtk_box_set_spacing (box, 0);
    gtk_widget_add_css_class (panel.widget, "asset-placement");
    auto *section = gtk_label_new (C_ ("section", "placement"));
    auto *grid = GTK_GRID (gtk_grid_new ());
    for (auto *row : { source, section, GTK_WIDGET (grid) })
      gtk_widget_set_margin_start (row, 7);
    gtk_box_prepend (box, source);
    gtk_box_insert_child_after (box, section,
                                field_control (panel, "opacity"));
    gtk_box_insert_child_after (box, GTK_WIDGET (grid),
                                field_control (panel, "scale_svg"));
    gtk_widget_add_css_class (GTK_WIDGET (grid), "alignment-grid");
    gtk_grid_set_row_spacing (grid, 3);
    gtk_grid_set_column_spacing (grid, 3);
    gtk_widget_set_hexpand (label, true);
    gtk_label_set_xalign (GTK_LABEL (label), 0);
    gtk_grid_attach (grid, label, 0, 0, 1, 3);
    bind_input (label,
                { .double_click = [align] (pointer_sample) { align (4); } });
    constexpr std::array names{ N_ ("top left"),    N_ ("top center"),
                                N_ ("top right"),   N_ ("middle left"),
                                N_ ("center"),      N_ ("middle right"),
                                N_ ("bottom left"), N_ ("bottom center"),
                                N_ ("bottom right") };
    for (int i = 0; i < 9; ++i)
      {
        auto *button = gtk_toggle_button_new ();
        buttons[i] = GTK_TOGGLE_BUTTON (button);
        if (i)
          gtk_toggle_button_set_group (buttons[i], buttons[0]);
        gtk_widget_add_css_class (button, "flat");
        gtk_widget_add_css_class (button, "image-button");
        gtk_widget_set_tooltip_text (button, _ (names[i]));
        gtk_accessible_update_property (GTK_ACCESSIBLE (button),
                                        GTK_ACCESSIBLE_PROPERTY_LABEL,
                                        _ (names[i]), -1);
        auto *icon = gtk_drawing_area_new ();
        gtk_widget_set_size_request (icon, 15, 15);
        gtk::draw (GTK_DRAWING_AREA (icon),
                   [i] (GtkDrawingArea *self, cairo_t *cr, int w, int h)
                     {
                       GdkRGBA color;
                       gtk_widget_get_color (GTK_WIDGET (self), &color);
                       gdk_cairo_set_source_rgba (cr, &color);
                       cairo_set_line_width (cr, 1);
                       const double x = .5 + (i % 3) * (w - 1) / 2;
                       const double y = .5 + (i / 3) * (h - 1) / 2;
                       if (i % 3 != 1 || i == 4)
                         {
                           cairo_move_to (cr, x, 0);
                           cairo_line_to (cr, x, h);
                         }
                       if (i / 3 != 1 || i == 4)
                         {
                           cairo_move_to (cr, 0, y);
                           cairo_line_to (cr, w, y);
                         }
                       cairo_stroke (cr);
                     });
        gtk_button_set_child (GTK_BUTTON (button), icon);
        gtk_grid_attach (grid, button, i % 3 + 1, i / 3, 1, 1);
        links.push_back (
            gtk::connect (button, "clicked", [align, i] { align (i); }));
      }
  }
};
}
