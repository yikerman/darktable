/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/workspace.hpp"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/desktop/input.h"

#include <algorithm>
#include <glib/gi18n.h>
#include <utility>

namespace dt
{
GtkWindow *
open_window (GtkApplication *app, const char *title)
{
  auto *window = GTK_WINDOW (gtk_application_window_new (app));
  gtk_window_set_title (window, title);
  gtk_window_set_default_size (window, 1024, 720);
  return window;
}

namespace
{
constexpr int min_side = 150, max_side = 1500, min_center = 650;
struct DtColumns
{
  GtkWidget parent;
  int left, right, previous_width;
  int dragged_left, dragged_right;
};
using DtColumnsClass = GtkWidgetClass;
G_DEFINE_FINAL_TYPE (DtColumns, dt_columns, GTK_TYPE_WIDGET)

void
_dispose (GObject *object)
{
  while (auto *child = gtk_widget_get_first_child (GTK_WIDGET (object)))
    gtk_widget_unparent (child);
  G_OBJECT_CLASS (dt_columns_parent_class)->dispose (object);
}

void
_measure (GtkWidget *row, GtkOrientation direction, int, int *minimum,
          int *natural, int *, int *)
{
  auto *columns
      = G_TYPE_CHECK_INSTANCE_CAST (row, dt_columns_get_type (), DtColumns);
  auto *left = gtk_widget_get_first_child (row),
       *right = gtk_widget_get_last_child (row);
  *minimum = *natural = 0;
  for (auto *child = left; child; child = gtk_widget_get_next_sibling (child))
    if (gtk_widget_should_layout (child))
      {
        int a, b;
        gtk_widget_measure (child, direction, -1, &a, &b, nullptr, nullptr);
        if (direction == GTK_ORIENTATION_HORIZONTAL)
          {
            const int width = child == left    ? columns->left
                              : child == right ? columns->right
                                               : 0;
            *minimum += width ? std::max (a, min_side) : a;
            *natural += width ? std::max (a, width) : b;
          }
        else
          {
            *minimum = std::max (*minimum, a);
            *natural = std::max (*natural, b);
          }
      }
}

int
_center_width (GtkWidget *middle)
{
  // a toolbar wider than the canvas minimum would sit under the sidebar
  int required;
  gtk_widget_measure (middle, GTK_ORIENTATION_HORIZONTAL, -1, &required,
                      nullptr, nullptr, nullptr);
  return std::max (min_center, required);
}

void
_allocate (GtkWidget *row, int width, int height, int)
{
  auto *columns
      = G_TYPE_CHECK_INSTANCE_CAST (row, dt_columns_get_type (), DtColumns);
  auto *left = gtk_widget_get_first_child (row),
       *right = gtk_widget_get_last_child (row),
       *middle = gtk_widget_get_next_sibling (left);
  const auto floor = [] (GtkWidget *w)
    {
      if (!gtk_widget_should_layout (w))
        return 0;
      int n;
      gtk_widget_measure (w, GTK_ORIENTATION_HORIZONTAL, -1, &n, nullptr,
                          nullptr, nullptr);
      return std::max (min_side, n);
    };
  const int l = floor (left), r = floor (right);
  int a = l ? std::max (l, columns->left) : 0,
      b = r ? std::max (r, columns->right) : 0;
  const auto fit = [&] (int center)
    {
      int excess = a + b + center - width;
      const auto shrink = [&] (int &w, int low)
        {
          const int n = std::clamp (excess, 0, w - low);
          w -= n;
          excess -= n;
        };
      // gtk.c:1687 - shrink the widest side first, preserving the canvas
      if (a < b)
        shrink (b, r);
      shrink (a, l);
      shrink (b, r);
    };
  const auto place = [height] (GtkWidget *child, int x, int w)
    {
      GtkAllocation allocation{ x, 0, w, height };
      gtk_widget_size_allocate (child, &allocation, -1);
    };
  // the first allocation can precede maximization. only a real shrink
  // against the canvas minimum replaces the requested sidebar widths
  if (width < std::exchange (columns->previous_width, width))
    {
      fit (min_center);
      if (a)
        columns->left = std::min (columns->left, a);
      if (b)
        columns->right = std::min (columns->right, b);
    }
  fit (_center_width (middle));
  if (a)
    place (left, 0, a);
  place (middle, a, width - a - b);
  if (b)
    place (right, width - b, b);
}
void
dt_columns_class_init (DtColumnsClass *type)
{
  G_OBJECT_CLASS (type)->dispose = gtk::entry<_dispose>;
  type->measure = gtk::entry<_measure>;
  type->size_allocate = gtk::entry<_allocate>;
}
void
dt_columns_init (DtColumns *self)
{
  self->left = self->right = 270;
}

GtkBox *
_box (GtkOrientation direction)
{
  return GTK_BOX (gtk_box_new (direction, 0));
}

GtkWidget *
_border (panel_side side, GtkWidget *outer, const char *label)
{
  const bool vertical = side == panel_side::left || side == panel_side::right;
  auto *border = gtk_drawing_area_new ();
  gtk_widget_add_css_class (border, "outer-border");
  gtk_widget_set_size_request (border, vertical ? 10 : -1, vertical ? -1 : 10);
  gtk_widget_set_tooltip_text (border, label);
  gtk::draw (
      GTK_DRAWING_AREA (border),
      [outer, vertical, side] (GtkDrawingArea *area, cairo_t *cr, int w, int h)
        {
          const bool forward
              = gtk_widget_get_visible (outer)
                == (side == panel_side::right || side == panel_side::bottom);
          GdkRGBA color;
          gtk_widget_get_color (GTK_WIDGET (area), &color);
          gdk_cairo_set_source_rgba (cr, &color);
          cairo_translate (cr, w * .5, h * .5);
          if (!vertical)
            cairo_rotate (cr, G_PI_2);
          cairo_scale (cr, forward ? 1 : -1, 1);
          cairo_move_to (cr, -5, -10);
          cairo_line_to (cr, 5, 0);
          cairo_line_to (cr, -5, 10);
          cairo_fill (cr);
        });
  return border;
}

panel_region
_region (panel_side side, const char *name, const char *label)
{
  const bool vertical = side == panel_side::left || side == panel_side::right;
  const auto direction
      = vertical ? GTK_ORIENTATION_VERTICAL : GTK_ORIENTATION_HORIZONTAL;
  auto *box = _box (direction);
  panel_region result{
    GTK_WIDGET (box), { _box (direction), _box (direction), _box (direction) }
  };
  gtk_widget_set_hexpand (GTK_WIDGET (result.slots[1]), !vertical);
  gtk_widget_set_vexpand (GTK_WIDGET (result.slots[1]), vertical);
  gtk_box_append (box, GTK_WIDGET (result.slots[0]));
  if (vertical)
    {
      auto *scroll = GTK_SCROLLED_WINDOW (gtk_scrolled_window_new ());
      // leave room to operate a row even with a horizontal scrollbar
      gtk_scrolled_window_set_min_content_height (scroll, 48);
      gtk_scrolled_window_set_overlay_scrolling (scroll, false);
      gtk_scrolled_window_set_placement (scroll, side == panel_side::left
                                                     ? GTK_CORNER_TOP_RIGHT
                                                     : GTK_CORNER_TOP_LEFT);
      gtk_scrolled_window_set_policy (scroll, GTK_POLICY_NEVER,
                                      GTK_POLICY_AUTOMATIC);
      gtk_scrolled_window_set_child (scroll, GTK_WIDGET (result.slots[1]));
      gtk_widget_add_css_class (GTK_WIDGET (scroll), "sidebar");
      gtk_box_append (box, GTK_WIDGET (scroll));
    }
  else
    gtk_box_append (box, GTK_WIDGET (result.slots[1]));
  gtk_box_append (box, GTK_WIDGET (result.slots[2]));
  if (label && (vertical || side == panel_side::bottom))
    {
      result.widget = gtk_overlay_new ();
      gtk_widget_set_vexpand (result.widget, vertical);
      gtk_overlay_set_child (GTK_OVERLAY (result.widget), GTK_WIDGET (box));
      auto *handle = result.handle = gtk_drawing_area_new ();
      gtk_widget_set_size_request (handle, vertical ? 5 : -1,
                                   vertical ? -1 : 5);
      if (vertical)
        gtk_widget_set_halign (handle, side == panel_side::left
                                           ? GTK_ALIGN_END
                                           : GTK_ALIGN_START);
      else
        gtk_widget_set_valign (handle, GTK_ALIGN_START);
      gtk_widget_set_cursor_from_name (handle,
                                       vertical ? "ew-resize" : "ns-resize");
      gtk_overlay_add_overlay (GTK_OVERLAY (result.widget), handle);
    }
  gtk_widget_set_name (result.widget, name);
  if (label)
    result.border = _border (side, result.widget, label);
  return result;
}
}

workspace
show_workspace (GtkWindow *window, GtkWidget *center, bool desktop)
{
  auto *root = _box (GTK_ORIENTATION_VERTICAL);
  auto *grid = GTK_GRID (gtk_grid_new ());
  auto *stack = _box (GTK_ORIENTATION_VERTICAL);
  auto *row = GTK_WIDGET (g_object_new (dt_columns_get_type (), nullptr));
  const auto left
      = _region (panel_side::left, "left", desktop ? _ ("left") : nullptr),
      right
      = _region (panel_side::right, "right", desktop ? _ ("right") : nullptr),
      header = _region (panel_side::header, "top-hinter",
                        desktop ? _ ("top") : nullptr),
      bottom = _region (panel_side::bottom, "bottom",
                        desktop ? _ ("bottom") : nullptr),
      top_bar = _region (panel_side::top_toolbar, "header-toolbar", nullptr),
      bottom_bar
      = _region (panel_side::bottom_toolbar, "footer-toolbar", nullptr);
  workspace shell{
    header.slots[1], left.slots[1],
    right.slots[1],  bottom.slots[1],
    center,          { left, right, bottom, header, top_bar, bottom_bar }
  };
  if (desktop)
    {
      gtk_box_append (root, header.border);
      gtk_widget_add_css_class (GTK_WIDGET (root), "workspace");
    }
  else
    gtk_widget_add_css_class (header.widget, "toolbar");
  gtk_box_append (root, GTK_WIDGET (grid));
  gtk_widget_set_vexpand (GTK_WIDGET (grid), true);
  gtk_grid_attach (grid, header.widget, 1, 0, 1, 1);
  if (desktop)
    {
      gtk_grid_attach (grid, left.border, 0, 0, 1, 2);
      gtk_grid_attach (grid, right.border, 2, 0, 1, 2);
    }
  auto *overlay = gtk_overlay_new ();
  gtk_overlay_set_child (GTK_OVERLAY (overlay), row);
  gtk_grid_attach (grid, overlay, 1, 1, 1, 1);
  gtk_widget_set_hexpand (row, true);
  gtk_widget_set_vexpand (row, true);
  gtk_widget_set_parent (left.widget, row);
  gtk_widget_set_parent (GTK_WIDGET (stack), row);
  gtk_widget_set_parent (right.widget, row);
  gtk_box_append (stack, top_bar.widget);
  gtk_box_append (stack, center);
  gtk_box_append (stack, bottom_bar.widget);
  gtk_widget_set_vexpand (center, true);
  gtk_widget_set_hexpand (center, true);
  gtk_widget_set_focusable (center, true);
  gtk_grid_attach (grid, bottom.widget, 1, 2, 1, 1);
  if (desktop)
    gtk_box_append (root, bottom.border);
  gtk_window_set_child (window, GTK_WIDGET (root));
  gtk_widget_grab_focus (center);
  return shell;
}

void
workspace::controls (bool visible) const
{
  for (auto &r : regions)
    if (r.border)
      gtk_widget_set_visible (r.border, visible);
}

void
workspace::show (panel_side side, bool visible) const
{
  auto &r = region (side);
  if (!visible)
    {
      auto *focus = gtk_root_get_focus (gtk_widget_get_root (center));
      if (focus && gtk_widget_is_ancestor (focus, r.widget))
        gtk_widget_grab_focus (center);
    }
  gtk_widget_set_visible (r.widget, visible);
  if (r.border)
    gtk_widget_queue_draw (r.border);
}

static int &
_width (GtkWidget *row, panel_side side)
{
  auto *columns
      = G_TYPE_CHECK_INSTANCE_CAST (row, dt_columns_get_type (), DtColumns);
  return side == panel_side::left ? columns->left : columns->right;
}

static int &
_dragged (GtkWidget *row, panel_side side)
{
  auto *columns
      = G_TYPE_CHECK_INSTANCE_CAST (row, dt_columns_get_type (), DtColumns);
  return side == panel_side::left ? columns->dragged_left
                                  : columns->dragged_right;
}

int
workspace::size (panel_side side) const
{
  auto *widget = region (side).widget;
  if (side == panel_side::bottom)
    {
      int height;
      gtk_widget_get_size_request (widget, nullptr, &height);
      return height;
    }
  return _width (gtk_widget_get_parent (widget), side);
}

void
workspace::set_size (panel_side side, int pixels, int initial) const
{
  auto *widget = region (side).widget;
  if (side == panel_side::bottom)
    gtk_widget_set_size_request (
        widget, -1, std::clamp (pixels ? pixels : initial, 64, 400));
  else
    {
      auto *row = gtk_widget_get_parent (widget);
      if (!pixels)
        pixels = _dragged (row, side);
      _width (row, side)
          = std::clamp (pixels ? pixels : initial, min_side, max_side);
      gtk_widget_queue_resize (row);
    }
}

void
workspace::bind (panel_side side, std::function<void ()> toggle,
                 std::function<void ()> hide,
                 std::function<void ()> constrained) const
{
  const auto &r = region (side);
  bind_input (r.border, { .press = [toggle] (pointer_sample)
                            {
                              toggle ();
                              return true;
                            } });
  if (!r.handle)
    return;
  const workspace layout = *this;
  bind_input (
      r.handle,
      { .drag =
            [layout, side, constrained, start = 0., before = 0, moved = false,
             warned = false] (drag_phase phase, pointer_sample p) mutable
          {
            auto *handle = layout.region (side).handle;
            const auto pos = graphene_point_t{ float (p.x), float (p.y) };
            graphene_point_t point;
            if (!gtk_widget_compute_point (
                    handle, GTK_WIDGET (gtk_widget_get_root (handle)), &pos,
                    &point))
              return;
            const double offset = side == panel_side::left    ? point.x
                                  : side == panel_side::right ? -point.x
                                                              : -point.y;
            if (phase == drag_phase::begin)
              {
                start = offset;
                before
                    = side == panel_side::bottom
                          ? layout.size (side) - int (p.y)
                          : gtk_widget_get_width (layout.region (side).widget);
                moved = false;
                warned = false;
                return;
              }
            if (phase == drag_phase::cancel || (!moved && offset == start))
              return;
            moved = true;
            int next = before + int (offset - start);
            if (side != panel_side::bottom)
              {
                const int limit = std::max (
                    min_side,
                    gtk_widget_get_width (layout.region (side).widget)
                        + gtk_widget_get_width (layout.center)
                        - _center_width (
                            gtk_widget_get_parent (layout.center)));
                if (next > limit + 2 && !warned)
                  {
                    constrained ();
                    warned = true;
                  }
                if (next <= limit)
                  warned = false;
                next = std::clamp (next, min_side, std::min (max_side, limit));
                _dragged (gtk_widget_get_parent (layout.region (side).widget),
                          side) = next;
              }
            layout.set_size (side, next);
          },
        .double_click = [hide] (pointer_sample) { hide (); } });
}

void
move_panel (GtkWidget *panel, GtkBox *destination)
{
  auto *from = GTK_BOX (gtk_widget_get_parent (panel));
  if (from == destination)
    return;
  auto *focus = gtk_root_get_focus (gtk_widget_get_root (panel));
  const bool restore
      = focus && (panel == focus || gtk_widget_is_ancestor (focus, panel));
  g_object_ref (panel);
  gtk_box_remove (from, panel);
  gtk_box_append (destination, panel);
  g_object_unref (panel);
  if (restore)
    gtk_widget_grab_focus (focus);
}

void
next_frame (GtkWidget *receiver, std::function<void ()> run)
{
  gtk::each_frame (receiver,
                   [run = std::move (run)]
                     {
                       run ();
                       return false;
                     });
}
}
