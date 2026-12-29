/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/desktop/curve.h"
#include "ui/gui/view_router.hpp"
#include "ui/views/darkroom.hpp"
#include "ui/views/inspection.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <glib/gi18n.h>

namespace dt
{
namespace
{
constexpr auto graph_height = setting<int>{
  "plugins/darkroom/navigation", "graphheight", "", 200, 100, 300
};

struct thumbnail
{
  double left, top, width, height;
  thumbnail (GtkWidget *widget, pixel_rect bounds)
  {
    const double w = gtk_widget_get_width (widget),
                 h = gtk_widget_get_height (widget);
    const double scale = std::min (w / bounds.width, h / bounds.height);
    width = scale * bounds.width;
    height = scale * bounds.height;
    left = (w - width) / 2;
    top = (h - height) / 2;
  }
};

struct navigator
{
  darkroom &room;
  GtkPicture *picture;
  GtkWidget *box;
  GtkMenuButton *choice;
  std::weak_ptr<const render_frame> displayed{};
  gtk::weak<GtkWidget> bound{};
  std::array<const char *, 9> levels{
    _ ("small"), _ ("fit"), C_ ("navigationbox", "fill"),
    "50%",       "100%",    "200%",
    "400%",      "800%",    "1600%"
  };

  explicit navigator (darkroom &room)
      : room (room), picture (GTK_PICTURE (gtk_picture_new ())),
        choice (GTK_MENU_BUTTON (gtk_menu_button_new ()))
  {
  }

  void
  refresh ()
  {
    auto *canvas = room.canvas ();
    const auto current = room.panel_frame ();
    const bool mapped = canvas && canvas_mapping (canvas);
    if (!current || !mapped)
      {
        gtk_picture_set_paintable (picture, nullptr);
        displayed.reset ();
        if (!mapped)
          return;
      }
    else if (current != displayed.lock ())
      {
        displayed = current;
        g_autoptr (GdkTexture) image = frame_texture (*current);
        gtk_picture_set_paintable (picture, GDK_PAINTABLE (image));
      }
    const auto z = canvas_magnification (canvas);
    const auto label
        = z.mode == zoom_mode::fixed
              ? std::format ("{:.0f}%", z.scale * 100)
              : std::string (levels[z.mode == zoom_mode::small ? 0
                                    : z.mode == zoom_mode::fit ? 1
                                                               : 2]);
    gtk_menu_button_set_label (choice, label.c_str ());
    gtk_widget_queue_draw (box);
  }

  void
  draw (const paint_context &ctx) const
  {
    if (!bound)
      return;
    const auto map = canvas_mapping (bound.get ());
    if (!map)
      return;
    const thumbnail frame (box, map->bounds);
    const double x = frame.width / (map->scale * map->bounds.width);
    const double y = frame.height / (map->scale * map->bounds.height);
    const double w = x * gtk_widget_get_width (bound.get ()),
                 h = y * gtk_widget_get_height (bound.get ());
    if (w >= frame.width && h >= frame.height)
      return;
    cairo_save (ctx.cr);
    cairo_rectangle (ctx.cr, frame.left, frame.top, frame.width, frame.height);
    cairo_clip (ctx.cr);
    cairo_rectangle (ctx.cr, frame.left, frame.top, frame.width, frame.height);
    cairo_rectangle (ctx.cr, frame.left - map->origin.x * x,
                     frame.top - map->origin.y * y, w, h);
    cairo_set_fill_rule (ctx.cr, CAIRO_FILL_RULE_EVEN_ODD);
    cairo_set_source_rgba (ctx.cr, 0, 0, 0, .5);
    cairo_fill (ctx.cr);
    cairo_rectangle (ctx.cr, frame.left - map->origin.x * x,
                     frame.top - map->origin.y * y, w, h);
    cairo_set_line_width (ctx.cr, 3);
    cairo_set_source_rgb (ctx.cr, 0, 0, 0);
    cairo_stroke_preserve (ctx.cr);
    cairo_set_line_width (ctx.cr, 1);
    cairo_set_source_rgb (ctx.cr, 1, 1, 1);
    cairo_stroke (ctx.cr);
    cairo_restore (ctx.cr);
  }

  void
  move (pointer_sample p)
  {
    if (!bound)
      return;
    const auto map = canvas_mapping (bound.get ());
    if (!map)
      return;
    const thumbnail frame (box, map->bounds);
    position_canvas (
        bound.get (),
        { std::clamp ((p.x - frame.left) / frame.width, 0., 1.),
          std::clamp ((p.y - frame.top) / frame.height, 0., 1.) });
  }
};

panel_instance
_navigation (desk &d)
{
  auto view = std::make_shared<navigator> (*d.editor ());
  const auto weak = std::weak_ptr (view);
  auto *panel = GTK_OVERLAY (gtk_overlay_new ());
  const auto refresh = [weak]
    {
      if (auto v = weak.lock ())
        v->refresh ();
    };
  gtk::on (view->picture, "map",
           [weak, refresh]
             {
               if (auto v = weak.lock ())
                 {
                   v->room.navigation_mapped (refresh);
                   v->refresh ();
                 }
             });
  gtk::on (view->picture, "unmap",
           [weak]
             {
               if (auto v = weak.lock ())
                 v->room.navigation_mapped ({});
             });
  gtk_overlay_add_overlay (panel, GTK_WIDGET (view->picture));
  gtk_picture_set_can_shrink (view->picture, true);
  view->box = drawing_area (_ ("navigation"), 1, 1,
                            [weak] (const paint_context &ctx)
                              {
                                if (auto v = weak.lock ())
                                  {
                                    v->draw (ctx);
                                    draw_graph_handle (v->box, ctx);
                                  }
                              });
  gtk_overlay_add_overlay (panel, view->box);
  gtk_overlay_set_measure_overlay (panel, view->box, true);
  bind_graph (
      view->box,
      { d.settings ().get (graph_height), graph_height.minimum,
        graph_height.maximum,
        [weak, &d] (int height)
          {
            if (weak.lock ())
              d.settings ().set (graph_height, height);
          } },
      { .drag =
            [weak] (drag_phase phase, pointer_sample p)
          {
            if (auto v = weak.lock (); v && phase != drag_phase::cancel)
              v->move (p);
          },
        .scroll =
            [weak] (pointer_sample p, double, double dy)
          {
            if (auto v = weak.lock (); v && v->bound)
              scroll_canvas (v->bound.get (), dy < 0,
                             !(p.modifiers & GDK_CONTROL_MASK));
            return true;
          },
        .pinch =
            [weak] (pointer_sample p, double factor)
          {
            if (auto v = weak.lock (); v && v->bound)
              {
                auto *canvas = v->bound.get ();
                pinch_canvas (canvas,
                              { gtk_widget_get_width (canvas) * .5,
                                gtk_widget_get_height (canvas) * .5 },
                              factor, !(p.modifiers & GDK_CONTROL_MASK));
              }
          } });
  auto *choice = GTK_WIDGET (view->choice);
  gtk_widget_set_halign (choice, GTK_ALIGN_END);
  gtk_widget_set_valign (choice, GTK_ALIGN_END);
  gtk_widget_set_tooltip_text (choice, _ ("image zoom level"));
  gtk_overlay_add_overlay (panel, choice);
  auto *popover = GTK_POPOVER (gtk_popover_new ());
  gtk_menu_button_set_popover (view->choice, GTK_WIDGET (popover));
  auto *menu = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  gtk_popover_set_child (popover, GTK_WIDGET (menu));
  const auto select = [weak] (canvas_zoom zoom)
    {
      if (auto v = weak.lock (); v && v->bound)
        {
          gtk_menu_button_popdown (v->choice);
          set_magnification (v->bound.get (), zoom);
        }
    };
  const std::array modes{ zoom_mode::small, zoom_mode::fit, zoom_mode::fill };
  for (int i = 0; i < int (view->levels.size ()); ++i)
    {
      auto *button = gtk_button_new_with_label (view->levels[i]);
      gtk_widget_add_css_class (button, "flat");
      gtk_box_append (menu, button);
      gtk::on (button, "clicked",
               [select, i, modes]
                 {
                   select (i < 3 ? canvas_zoom{ modes[i] }
                                 : canvas_zoom{ zoom_mode::fixed,
                                                std::ldexp (1., i - 4) });
                 });
    }
  auto *entry = gtk_entry_new ();
  gtk_entry_set_placeholder_text (GTK_ENTRY (entry), _ ("zoom (%)"));
  gtk_editable_set_width_chars (GTK_EDITABLE (entry), 6);
  gtk::on (entry, "activate",
           [entry, select]
             {
               char *end = nullptr;
               const auto percent = g_ascii_strtod (
                   gtk_editable_get_text (GTK_EDITABLE (entry)), &end);
               if (percent > 0 && percent <= 1600
                   && (!*end || std::string_view (end) == "%"))
                 select ({ zoom_mode::fixed, percent / 100 });
             });
  gtk_box_append (menu, entry);
  return { GTK_WIDGET (panel), view, [weak, refresh]
             {
               if (auto v = weak.lock ())
                 {
                   v->bound = v->room.canvas ();
                   if (v->bound)
                     on_canvas_move (v->bound.get (), refresh);
                   v->refresh ();
                 }
             } };
}
}
namespace parts
{
extern const part navigation{
  .panels
  = { { .name = "navigation",
        .label = N_ ("navigation"),
        .views = { "darkroom" },
        .side = panel_side::left,
        .position = 0,
        .build = _navigation,
        .heading = false,
        .slot = panel_slot::start,
        .help = "module-reference/utility-modules/darkroom/navigation/" } }
};
}
}
