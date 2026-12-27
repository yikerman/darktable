/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/metadata_tags.hpp"
#include "ui/gui/view_router.hpp"

#include <glib/gi18n.h>

namespace dt
{
namespace labels
{
void
bind_row_move (GtkWidget *row, GtkWidget *container,
               std::function<bool (GtkWidget *, double)> receive)
{
  auto *source = gtk_drag_source_new ();
  gtk_drag_source_set_actions (source, GDK_ACTION_MOVE);
  gtk::on (source, "prepare",
           [row]
             {
               return gtk::owned<GdkContentProvider> (
                   gdk_content_provider_new_typed (GTK_TYPE_WIDGET, row));
             });
  gtk::on (source, "drag-begin",
           [row, container] (GtkDragSource *drag)
             {
               gtk::attach<gtk::weak<GtkDragSource>> (container, drag);
               g_autoptr (GdkPaintable) icon = gtk_widget_paintable_new (row);
               gtk_drag_source_set_icon (drag, icon, 0, 0);
             });
  gtk::on (source, "drag-end",
           [owner = gtk::weak<GtkWidget> (container)]
             {
               if (owner)
                 gtk::detach<gtk::weak<GtkDragSource>> (owner.get ());
             });
  gtk_widget_add_controller (row, GTK_EVENT_CONTROLLER (source));
  auto *target = gtk_drop_target_new (GTK_TYPE_WIDGET, GDK_ACTION_MOVE);
  gtk::on (target, "drop",
           [row, container, receive = std::move (receive)] (
               GtkDropTarget *, const GValue *value, double, double y)
             {
               auto *from = GTK_WIDGET (g_value_get_object (value));
               auto *active
                   = gtk::attached<gtk::weak<GtkDragSource>> (container);
               return active && *active
                      && gtk_widget_is_ancestor (from, container)
                      && gtk_widget_get_mapped (row) && receive (from, y);
             });
  gtk_widget_add_controller (row, GTK_EVENT_CONTROLLER (target));
}

const setting<bool> omit_hierarchy{ "tagging", "omit_tag_hierarchy",
                                    N_ ("omit hierarchy in simple tag lists"),
                                    false };
const setting<bool> ask_delete{ "plugins/lighttable/tagging",
                                "ask_before_delete_tag",
                                N_ ("ask before deleting a tag"), true };
const setting<bool> pretty_location{ "plugins/lighttable/metadata_view",
                                     "pretty_location",
                                     N_ ("pretty print the image location"),
                                     true };
}

namespace parts
{
extern const part metadata{
  .panels
  = { { .name = "metadata",
        .label = N_ ("metadata editor"),
        .views = { "lighttable", "tethering" },
        .side = panel_side::right,
        .position = 30,
        .build = labels::metadata,
        .expanded = false,
        .help = "module-reference/utility-modules/shared/metadata-editor/" },
      { .name = "tagging",
        .label = N_ ("tagging"),
        .views = { "lighttable", "darkroom", "map", "tethering" },
        .side = panel_side::right,
        .position = 35,
        .build = labels::tagging,
        .expanded = false,
        .help = "module-reference/utility-modules/shared/tagging/",
        .preferences = labels::tag_preferences },
      { .name = "metadata_view",
        .label = N_ ("image information"),
        .views = {},
        .side = panel_side::left,
        .position = 299,
        .build = labels::information,
        .expanded = false,
        .help
        = "module-reference/utility-modules/shared/image-information/" } },
  .actions = { { "tagging/tag",
                 N_ ("tag"),
                 labels::tag,
                 { "lighttable", "darkroom", "map", "tethering" },
                 { { GDK_KEY_t, GDK_CONTROL_MASK } } },
               { "tagging/redo last tag",
                 N_ ("redo last tag"),
                 labels::repeat_tag,
                 { "lighttable", "darkroom", "map", "tethering" },
                 { { GDK_KEY_t, GDK_ALT_MASK } } } },
  .settings = { { "tagging",
                  N_ ("tagging and metadata"),
                  { &labels::omit_hierarchy, &labels::ask_delete,
                    &labels::pretty_location } } }
};
}
}
