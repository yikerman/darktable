/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/photo_groups.h"
#include "ui/gui/desktop/transfer.h"
#include "ui/gui/preferences_dialogs.hpp"
#include "ui/gui/view_router.hpp"
#include "ui/libs/file_jobs.hpp"
#include "ui/views/preview.hpp"

#include <algorithm>
#include <glib/gi18n.h>

namespace dt
{
namespace
{
struct lighttable
{
  desk &owner;
  thumb_table grid;
  GtkBox *center = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  GtkWidget *empty = gtk_box_new (GTK_ORIENTATION_VERTICAL, 14);
  std::size_t counted = 0;
  gtk::connections links;
  gtk::source resize;
  GtkEventController *release = gtk_event_controller_key_new ();

  explicit lighttable (desk &d)
      : owner (d), grid (d.browse (), d.workers (), d.thumbnails (),
                         [&d] (version_id id) { d.open (id); })
  {
    g_object_ref_sink (center);
    gtk_widget_set_halign (empty, GTK_ALIGN_CENTER);
    gtk_widget_set_valign (empty, GTK_ALIGN_CENTER);
    gtk_widget_set_vexpand (empty, true);
    auto *icon = gtk_image_new_from_icon_name ("folder-pictures-symbolic");
    gtk_image_set_pixel_size (GTK_IMAGE (icon), 52);
    gtk_box_append (GTK_BOX (empty), icon);
    auto *headline = gtk_label_new (_ ("no photographs in this collection"));
    gtk_widget_add_css_class (headline, "title-2");
    gtk_box_append (GTK_BOX (empty), headline);
    files::button (GTK_BOX (empty), _ ("choose photographs"),
                   [&d] { d.run ("import"); });
    gtk_box_append (center, empty);
    bind_board (d, grid, false);
    grid.observe ([&d] { d.changed (); });
    auto *surface = gtk_overlay_new ();
    auto *size = gtk_drawing_area_new ();
    gtk_widget_set_vexpand (surface, true);
    gtk_overlay_set_child (GTK_OVERLAY (surface), size);
    gtk_overlay_add_overlay (GTK_OVERLAY (surface), grid.widget ());
    links.push_back (gtk::connect (size, "resize",
                                   [this] (GtkDrawingArea *, int w, int h)
                                     {
                                       resize = gtk::idle (
                                           [this, w, h]
                                             {
                                               grid.resize (w, h);
                                               update_board (owner, grid,
                                                             false);
                                             });
                                     }));
    gtk_box_append (center, surface);
    gtk_event_controller_set_propagation_phase (release, GTK_PHASE_CAPTURE);
    links.push_back (gtk::connect (
        release, "key-released",
        [&d] (GtkEventControllerKey *, guint key)
          {
            if (gdk_keyval_to_lower (key) == GDK_KEY_w)
              release_preview (d);
            if (gdk_keyval_to_lower (key) == GDK_KEY_i && d.table ())
              d.table ()->show_info (false);
          }));
    links.push_back (gtk::connect (d.window (), "notify::is-active",
                                   [&d]
                                     {
                                       if (!gtk_window_is_active (d.window ()))
                                         release_preview (d);
                                       if (!gtk_window_is_active (d.window ())
                                           && d.table ())
                                         d.table ()->show_info (false);
                                     }));
    gtk_widget_add_controller (GTK_WIDGET (d.window ()), release);
    bind_transfer (
        GTK_WIDGET (center),
        [&d] (transfer_payload payload, std::optional<drop_point> point)
          {
            if (auto *order = std::get_if<version_transfer> (&payload))
              {
                auto &b = d.browse ();
                if (b.filter ().sort != browse_sort::custom
                    || order->session.value != b.generation ())
                  return false;
                auto before = point ? d.table ()->before (point->x, point->y)
                                    : std::optional<version_id>{};

                if (b.filter ().descending)
                  {
                    std::ranges::reverse (order->versions);
                    const auto next
                        = before ? *b.position (*before) : b.size ();
                    before = next ? std::optional (
                                        b.page (next - 1, 1).cell (0).id)
                                  : std::nullopt;
                  }
                if (std::ranges::contains (order->versions, before))
                  return false;
                move_versions (d.store (), d.events (), order->versions,
                               before);
                return true;
              }
            auto *files = std::get_if<local_files> (&payload);
            if (files)
              import_files (d, std::move (*files));
            return files != nullptr;
          });
  }

  ~lighttable ()
  {
    links.clear ();
    gtk_widget_remove_controller (GTK_WIDGET (owner.window ()), release);
    unbind_transfer (GTK_WIDGET (center));
    g_object_unref (center);
  }

  void
  update ()
  {
    const auto &browse = owner.browse ();
    gtk_widget_set_visible (empty, !browse.size ());
    gtk_widget_set_visible (gtk_widget_get_parent (grid.widget ()),
                            browse.size () != 0);
    update_board (owner, grid, false);
    if (std::exchange (counted, browse.size ()) == browse.size ())
      return;
    owner.report (std::to_string (browse.size ()) + " "
                  + ngettext ("photograph", "photographs", browse.size ()));
  }
};

view_instance
_build (desk &d)
{
  auto view = std::make_shared<lighttable> (d);
  return { .widget = GTK_WIDGET (view->center),
           .owner = view,
           .leave =
               [&d]
             {
               leave_preview (d);
               return std::string{};
             },
           .update = [v = view.get ()] { v->update (); },
           .busy = [v = view.get ()] { return bool (v->resize); },
           .table = &view->grid };
}

// a switch of the present filter
action_spec
_filter (const char *name, const char *label, bool browse_query::*field,
         int position, action_place place, painter icon)
{
  return { name,
           label,
           [field] (const action_call &c)
             {
               auto next = c.host.browse ().filter ();
               next.*field = !(next.*field);
               c.host.filter (std::move (next));
             },
           { "lighttable" },
           {},
           place,
           position,
           {},
           [field] (desk &d) { return d.browse ().filter ().*field; },
           std::move (icon) };
}

action_spec
_select (const char *name, const char *label, guint key, selection_mode mode)
{
  return { name,
           label,
           [mode] (const action_call &c)
             {
               auto &browse = c.host.browse ();
               const auto hover = browse.hovering ();
               if (const auto id = hover ? hover : browse.anchor ())
                 browse.select ({ browse.generation (), *id }, mode);
             },
           { "lighttable" },
           { { key } } };
}

}

namespace parts
{
extern const part lighttable{
  .views = { { "lighttable",
               N_ ("lighttable"),
               0,
               _build,
               { { GDK_KEY_l } },
               false,
               "lighttable/overview/" } },
  .actions = { _select ("select", N_ ("select single image"), GDK_KEY_Return,
                        selection_mode::replace),
               _select ("toggle", N_ ("select toggle image"), GDK_KEY_space,
                        selection_mode::toggle) }
};

extern const part collection{
  .actions
  = { _filter ("collection/hide_rejected", N_ ("hide rejected"),
               &browse_query::hide_rejected, 30, action_place::menu,
               [] (const paint_context &ctx)
                 {
                   auto *cr = ctx.cr;
                   cairo_arc (cr, .5, .5, .45, 0, 2 * G_PI);
                   cairo_move_to (cr, .7, .3);
                   cairo_line_to (cr, .3, .7);
                   cairo_move_to (cr, .3, .3);
                   cairo_line_to (cr, .7, .7);
                   cairo_stroke (cr);
                 }),
      _filter ("collection/group", N_ ("group versions"),
               &browse_query::group_sources, 31, action_place::toolbar_end,
               [] (const paint_context &ctx)
                 {
                   auto *cr = ctx.cr;
                   for (double offset : { 0., .1 })
                     {
                       cairo_move_to (cr, .3 - offset, .15 + offset);
                       cairo_line_to (cr, .95 - offset, .15 + offset);
                       cairo_line_to (cr, .95 - offset, .65 + offset);
                     }
                   cairo_stroke (cr);
                   cairo_rectangle (cr, .05, .35, .7, .5);
                   if (ctx.state & GTK_STATE_FLAG_CHECKED)
                     cairo_fill (cr);
                   else
                     cairo_stroke (cr);
                 }),
      { "collection/expand",
        N_ ("expand group"),
        [] (const action_call &c)
          {
            auto &browse = c.host.browse ();
            const auto row
                = browse.page (*browse.position (*browse.anchor ()), 1);
            if (browse.expand (row.cell (0), !row.rows.front ().expanded))
              c.host.table ()->refresh ();
          },
        { "lighttable" },
        {},
        action_place::menu,
        32,
        [] (const action_call &c)
          {
            const auto &browse = c.host.browse ();
            return browse.filter ().group_sources && browse.anchor ()
                   && browse.position (*browse.anchor ());
          } } }
};
}
}
