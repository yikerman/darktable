/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "core/decoded_image.h"
#include "ops/flip/settings.h"
#include "ui/gtk_ffi.hpp"
#include "ui/libs/modulegroups.hpp"
#include <glib/gi18n.h>

namespace dt::ops
{
panel_content
flip_panel (const panel_context &context, instance_id id)
{
  auto *row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 3);
  auto *label = gtk_label_new (_ ("transform"));
  gtk_widget_set_hexpand (label, true);
  gtk_label_set_xalign (GTK_LABEL (label), 0);
  gtk_box_append (GTK_BOX (row), label);
  auto links = std::make_shared<gtk::connections> ();
  auto add = [&] (orientation step, const char *icon, const char *title)
    {
      auto *button = gtk_button_new_from_icon_name (icon);
      gtk_widget_add_css_class (button, "flat");
      gtk_widget_set_tooltip_text (button, title);
      gtk_accessible_update_property (
          GTK_ACCESSIBLE (button), GTK_ACCESSIBLE_PROPERTY_LABEL, title, -1);
      gtk_box_append (GTK_BOX (row), button);
      links->push_back (gtk::connect (
          button, "clicked",
          [context, id, step]
            {
              const auto source
                  = context.original ? context.original->facts.exif_orientation
                                     : 1;
              context.actions.send (context.editor.id (),
                                    orient_photo{ id, step, source });
            }));
      return button;
    };
  auto *first = add (orientation::left, "object-rotate-left-symbolic",
                     _ ("rotate 90 degrees CCW"));
  add (orientation::right, "object-rotate-right-symbolic",
       _ ("rotate 90 degrees CW"));
  add (orientation::horizontal, "object-flip-horizontal-symbolic",
       _ ("flip horizontally"));
  add (orientation::vertical, "object-flip-vertical-symbolic",
       _ ("flip vertically"));
  return { .widget = row,
           .unbind = [links] { links->clear (); },
           .primary = first };
}
}
