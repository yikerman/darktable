/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/accelerators.hpp"
#include "ui/gui/module_header.hpp"
#include "ui/libs/modulegroups.hpp"

namespace dt
{
GtkWidget *
quick_access (std::span<const exposure_target> targets, edit_session &editor,
              edit_actions &actions, edit_events &events)
{
  auto *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 6);
  gtk_widget_add_css_class (box, "quick-access");
  for (const auto target : targets)
    gtk_box_append (GTK_BOX (box),
                    exposure_control (target, editor, actions, events));
  return box;
}

GtkWidget *
module_field (GtkWidget *root, std::string_view key, field_lookup lookup)
{
  if (!root
      || (lookup != field_lookup::any
          && (!gtk_widget_get_visible (root)
              || !gtk_widget_is_sensitive (root))))
    return nullptr;
  if (const auto *field = gtk::attached<field_address> (root);
      field && field->key == key)
    return root;
  // a collapsed expander unparents its child without disabling the controls
  if (GTK_IS_EXPANDER (root))
    {
      auto *section = GTK_EXPANDER (root);
      auto *field
          = module_field (gtk_expander_get_child (section), key, lookup);
      if (field && lookup == field_lookup::reveal)
        gtk_expander_set_expanded (section, true);
      return field;
    }
  for (auto *child = gtk_widget_get_first_child (root); child;
       child = gtk_widget_get_next_sibling (child))
    if (auto *field = module_field (child, key, lookup))
      return field;
  return nullptr;
}

panel_content
project_fields (GtkWidget *root, std::span<const std::string> keys)
{
  // leave the exact slot in the original panel so neighboring controls
  // can move independently, in either order
  struct moved
  {
    GtkWidget *widget;
    gtk::weak<GtkWidget> slot;
  };
  std::vector<moved> fields;
  auto *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 4));
  gtk_widget_add_css_class (GTK_WIDGET (box), "quick-access");
  for (const auto &key : keys)
    {
      if (key.empty ())
        continue;
      auto *w = module_field (root, key);
      if (!w)
        continue;
      auto *parent = gtk_widget_get_parent (w);
      if (!GTK_IS_BOX (parent) && !GTK_IS_GRID (parent))
        continue;
      auto *slot = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
      gtk_widget_set_visible (slot, false);
      auto keep = gtk::hold (w);
      if (GTK_IS_BOX (parent))
        {
          gtk_box_insert_child_after (GTK_BOX (parent), slot, w);
          gtk_box_remove (GTK_BOX (parent), w);
        }
      else
        {
          int x, y, width, height;
          gtk_grid_query_child (GTK_GRID (parent), w, &x, &y, &width, &height);
          gtk_grid_remove (GTK_GRID (parent), w);
          gtk_grid_attach (GTK_GRID (parent), slot, x, y, width, height);
        }
      gtk_box_append (box, w);
      fields.emplace_back (w, slot);
    }
  return { GTK_WIDGET (box), [fields = std::move (fields), box]
             {
               for (const auto &[w, slot] : fields)
                 {
                   if (!slot)
                     continue;
                   auto *parent = gtk_widget_get_parent (slot.get ());
                   auto keep = gtk::hold (w);
                   gtk_box_remove (box, w);
                   if (GTK_IS_BOX (parent))
                     {
                       gtk_box_insert_child_after (GTK_BOX (parent), w,
                                                   slot.get ());
                       gtk_box_remove (GTK_BOX (parent), slot.get ());
                     }
                   else if (GTK_IS_GRID (parent))
                     {
                       int x, y, width, height;
                       gtk_grid_query_child (GTK_GRID (parent), slot.get (),
                                             &x, &y, &width, &height);
                       gtk_grid_remove (GTK_GRID (parent), slot.get ());
                       gtk_grid_attach (GTK_GRID (parent), w, x, y, width,
                                        height);
                     }
                 }
             } };
}
}
