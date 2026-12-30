/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/desktop/input.h"
#include "ui/views/map.hpp"
#include "ui/views/preview.hpp"

#include <algorithm>
#include <cmath>
#include <glib/gi18n.h>

namespace dt
{
static panel_instance
_filmstrip (desk &d)
{
  struct filmstrip
  {
    desk &owner;
    thumb_table table;
    gtk::owned<GtkWidget> widget = gtk::hold (gtk_overlay_new ());
    std::optional<std::size_t> active;
    double center = 0;
    int x = 0;
    gtk::source resize;
    gtk::connections links;
    explicit filmstrip (desk &d)
        : owner (d),
          table (
              d.browse (), d.workers (), d.thumbnails (),
              [&d] (version_id id)
                {
                  if (d.view () == "map")
                    map_view::current (d).center (id);
                  else if (d.view () == "print" || d.view () == "tethering")
                    d.browse ().activate ({ d.browse ().generation (), id });
                  else
                    d.open (id);
                },
              d.editor () ? browse_mode::editing : browse_mode::collection)
    {
      bind_board (d, table, true);
      bind_input (
          widget.get (),
          { .scroll =
                [this] (pointer_sample point, double dx, double dy)
              {
                const auto delta = std::abs (dx) > std::abs (dy) ? dx : dy;
                if (!delta)
                  return false;
                const int width = gtk_widget_get_width (widget.get ());
                const int height = gtk_widget_get_height (widget.get ());
                const int direction = delta > 0 ? 1 : -1;
                if (point.modifiers == GDK_CONTROL_MASK)
                  {
                    const int step = std::abs (dx) > std::abs (dy) ? -direction
                                                                   : direction;
                    const int n = std::max (0, width / height / 2 + step);
                    owner.resize_filmstrip (width / (2 * n + 1));
                  }
                else
                  {
                    center += direction
                              * (point.modifiers == GDK_SHIFT_MASK
                                     ? double (width - height) / height
                                     : 1.);
                    arrange ();
                  }
                return true;
              },
            .capture = true,
            .discrete = true });
    }

    ~filmstrip () { unbind_input (widget.get ()); }

    void
    arrange ()
    {
      const int width = gtk_widget_get_width (widget.get ());
      const int height = gtk_widget_get_height (widget.get ());
      if (height <= 0 || width <= 0)
        return;
      const auto &browse = owner.browse ();
      auto id = browse.anchor ();
      if (owner.view () == "lighttable" && owner.table ()->view ().comparing ()
          && !owner.table ()->rows ().empty ())
        id = owner.table ()->rows ().front ().id;
      const auto at = id ? browse.position (*id) : std::nullopt;
      if (at && active != at)
        {
          const double reach
              = owner.view () != "map" && owner.settings ().get (center_strip)
                    ? 0.
                    : std::max (0., (double (width) / height - 1) / 2);
          center = active ? std::clamp (center, *at - reach, *at + reach)
                          : double (*at);
        }
      active = at;
      center = std::clamp (center, 0.,
                           std::max (0., double (browse.size ()) - 1));
      // the center may fall between two photographs when scrolling a page
      const double left = center - (double (width) / height - 1) / 2;
      const auto first = std::size_t (std::max (0., std::floor (left)));
      x = std::round ((first - left) * height);
      table.filmstrip ((width + height - 1) / height + 1, height, first);
      gtk_widget_set_visible (table.widget (), true);
      gtk_widget_queue_allocate (widget.get ());
    }
  };
  auto state = std::make_shared<filmstrip> (d);
  auto *strip = &state->table;
  auto *widget = state->widget.get ();
  auto *area = gtk_drawing_area_new ();
  gtk_overlay_set_child (GTK_OVERLAY (widget), area);
  gtk_widget_set_hexpand (widget, true);
  gtk_widget_set_vexpand (widget, true);
  gtk_widget_set_overflow (widget, GTK_OVERFLOW_HIDDEN);
  // the first allocation supplies the strip height and the visible rows
  gtk_widget_set_visible (strip->widget (), false);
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
  if (d.view () == "map")
    map_view::current (d).bind_filmstrip (*strip, widget);
  state->links.push_back (
      gtk::connect (area, "resize",
                    [s = state.get ()]
                      {
                        s->resize = gtk::idle (
                            [s]
                              {
                                s->arrange ();
                                update_board (s->owner, s->table, true);
                              });
                      }));
  state->links.push_back (gtk::connect (
      widget, "get-child-position",
      [strip, s = state.get ()] (GtkOverlay *overlay, GtkWidget *child,
                                 GdkRectangle *bounds)
        {
          if (child != strip->widget ())
            return false;
          const int height = gtk_widget_get_height (GTK_WIDGET (overlay));
          *bounds = { s->x, 0, height * int (strip->rows ().size ()), height };
          return true;
        }));
  auto update = [&d, strip, widget, s = state.get ()]
    {
      gtk_widget_set_visible (widget, d.view () != "lighttable"
                                          || d.table ()->view ().comparing ());
      s->arrange ();
      update_board (d, *strip, true);
    };
  update ();
  return { widget, state, update };
}

namespace parts
{
extern const part filmstrip{
  .panels
  = { { .name = "filmstrip",
        .label = N_ ("filmstrip"),
        .views = { "darkroom", "map", "lighttable", "print", "tethering" },
        .side = panel_side::bottom,
        .position = 0,
        .build = _filmstrip,
        .heading = false } }
};
}
}
