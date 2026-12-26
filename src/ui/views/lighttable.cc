/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/desktop/transfer.h"
#include "ui/gui/preferences_dialogs.hpp"
#include "ui/gui/view_router.hpp"
#include "ui/libs/file_jobs.hpp"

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
    gtk_box_append (center, grid.widget ());
    bind_transfer (GTK_WIDGET (center),
                   [&d] (transfer_payload payload, auto)
                     {
                       auto *files = std::get_if<local_files> (&payload);
                       if (files)
                         import_files (d, std::move (*files));
                       return files != nullptr;
                     });
  }

  ~lighttable ()
  {
    gtk_box_remove (center, grid.widget ());
    g_object_unref (center);
  }

  void
  update ()
  {
    const auto &browse = owner.browse ();
    gtk_widget_set_visible (empty, !browse.size ());
    gtk_widget_set_visible (grid.widget (), browse.size () != 0);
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
           .update = [v = view.get ()] { v->update (); },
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

std::vector<action_spec>
_ratings ()
{
  std::vector<action_spec> list;
  const auto add
      = [&] (std::string name, std::string label, guint key, facts_patch patch)
    {
      list.push_back ({ "rate/" + name,
                        std::move (label),
                        [patch] (const action_call &c)
                          {
                            change_facts (c.host.store (), c.host.events (),
                                          c.photos.versions, patch);
                          },
                        {},
                        { { key } } });
    };
  for (int n = 0; n <= 5; ++n)
    add (std::to_string (n), std::string (n, '*'), GDK_KEY_0 + n,
         { .rating = n, .rejected = false });
  list.front ().label = N_ ("no stars");
  add ("reject", N_ ("reject"), GDK_KEY_r, { .rejected = true });
  return list;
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
               &browse_query::hide_rejected, 30, action_place::toolbar,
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

extern const part ratings{ .actions = _ratings () };
}

namespace parts
{
extern const part culling{
  .actions
  = { { "culling",
        N_ ("culling"),
        [] (const action_call &c)
          {
            auto *table = c.host.table ();
            table->cull (table->culling () ? 0 : 2);
          },
        { "lighttable" },
        { { GDK_KEY_x } },
        action_place::footer_center,
        40,
        {},
        [] (desk &d) { return d.table () && d.table ()->culling () != 0; },
        [] (const paint_context &ctx)
          {
            auto *cr = ctx.cr;
            cairo_rectangle (cr, .16, .22, .31, .56);
            cairo_rectangle (cr, .53, .22, .31, .56);
            cairo_move_to (cr, .22, .36);
            cairo_line_to (cr, .4, .64);
            cairo_move_to (cr, .22, .64);
            cairo_line_to (cr, .4, .36);
            cairo_move_to (cr, .59, .36);
            cairo_line_to (cr, .68, .5);
            cairo_line_to (cr, .77, .36);
            cairo_move_to (cr, .68, .5);
            cairo_line_to (cr, .68, .64);
            cairo_stroke (cr);
            for (double x : { 0., 1. })
              {
                cairo_move_to (cr, x, .5);
                cairo_line_to (cr, .11 + x * .78, .4);
                cairo_line_to (cr, .11 + x * .78, .6);
                cairo_fill (cr);
              }
          } } }
};
}
}
