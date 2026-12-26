/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/desktop/input.h"
#include "ui/gui/view_router.hpp"

#include <algorithm>
#include <glib/gi18n.h>

namespace dt
{
static panel_instance
_filmstrip (desk &d)
{
  struct filmstrip
  {
    thumb_table table;
    gtk::source resize;
    gtk::connections links;
    explicit filmstrip (desk &d)
        : table (
              d.browse (), d.workers (), d.thumbnails (),
              [&d] (version_id id) { d.open (id); },
              d.editor () ? browse_mode::editing : browse_mode::collection)
    {
      // the grid consumes space before it can reach the window
      if (d.editor ())
        bind_input (table.widget (),
                    { .key =
                          [&d] (guint key, GdkModifierType mods)
                        {
                          const auto action
                              = d.actions ().match ({ key, mods }, d.view ());
                          return action
                                 && (action->name == "next"
                                     || action->name == "previous")
                                 && d.run (action->name);
                        },
                      .capture = true });
    }
    ~filmstrip () { unbind_input (table.widget ()); }
  };
  auto state = std::make_shared<filmstrip> (d);
  auto *strip = &state->table;
  auto *widget = gtk_overlay_new ();
  auto *area = gtk_drawing_area_new ();
  gtk_overlay_set_child (GTK_OVERLAY (widget), area);
  gtk_widget_set_hexpand (widget, true);
  gtk_widget_set_vexpand (widget, true);
  gtk_widget_set_overflow (widget, GTK_OVERFLOW_HIDDEN);
  gtk_overlay_add_overlay (GTK_OVERLAY (widget), strip->widget ());
  auto *indicator = gtk_drawing_area_new ();
  gtk_widget_set_size_request (indicator, 32, 16);
  gtk_widget_set_halign (indicator, GTK_ALIGN_CENTER);
  gtk_widget_set_valign (indicator, GTK_ALIGN_START);
  gtk_widget_set_can_target (indicator, false);
  gtk::draw (GTK_DRAWING_AREA (indicator),
             [] (GtkDrawingArea *widget, cairo_t *cr, int w, int h)
               {
                 GdkRGBA color;
                 gtk_widget_get_color (GTK_WIDGET (widget), &color);
                 gdk_cairo_set_source_rgba (cr, &color);
                 cairo_move_to (cr, 0, 0);
                 cairo_line_to (cr, w * .5, h);
                 cairo_line_to (cr, w, 0);
                 cairo_fill (cr);
               });
  gtk_widget_add_css_class (indicator, "filmstrip-marker");
  gtk_overlay_add_overlay (GTK_OVERLAY (widget), indicator);
  d.set_filmstrip (strip);
  state->links.push_back (gtk::connect (
      area, "resize",
      [strip, &pending = state->resize] (GtkDrawingArea *, int width,
                                         int height)
        {
          if (height > 0)
            pending = gtk::idle (
                [strip, width, height]
                  {
                    const int neighbors
                        = (width + 2 * height - 1) / (2 * height);
                    strip->filmstrip (2 * neighbors + 1, height);
                  });
        }));
  state->links.push_back (gtk::connect (
      widget, "get-child-position",
      [strip, &d] (GtkOverlay *overlay, GtkWidget *child, GdkRectangle *bounds)
        {
          if (child != strip->widget ())
            return false;
          const int height = gtk_widget_get_height (GTK_WIDGET (overlay));
          const auto rows = strip->rows ();
          const auto anchor = d.browse ().anchor ();
          auto current = std::ranges::find (rows, anchor, &browse_row::id);
          const int index
              = current == rows.end () ? 0 : current - rows.begin ();
          const int x
              = (gtk_widget_get_width (GTK_WIDGET (overlay)) - height) / 2
                - index * height;
          *bounds = { x, 0, height * int (rows.size ()), height };
          return true;
        }));
  return { widget, state };
}

namespace parts
{
extern const part filmstrip{ .panels = { { .name = "filmstrip",
                                           .label = N_ ("filmstrip"),
                                           .views = { "darkroom", "map" },
                                           .side = panel_side::bottom,
                                           .position = 0,
                                           .build = _filmstrip,
                                           .heading = false } } };
}
}
