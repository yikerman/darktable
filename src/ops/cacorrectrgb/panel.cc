/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/cacorrectrgb/settings.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/accelerators.hpp"
#include "ui/panels/typed_panel.hpp"

#include <cmath>
#include <glib/gi18n.h>

namespace dt::ops
{
panel_content
cacorrectrgb_panel (const panel_context &context, instance_id id)
{
  using settings = cacorrectrgb_settings;
  typed_panel<settings> controls (context, id);
  const auto describe = [id] (GtkWidget *widget, const field_spec &field)
    {
      gtk_widget_set_tooltip_text (widget, _ (field.tooltip));
      gtk::attach<field_address> (widget, id, field.key);
    };
  const auto choose = [&] (const char *key, auto member)
    {
      const auto &field = slider_spec (settings::name, key);
      std::vector<bauhaus::option> options;
      for (const auto *choice : field.choices)
        options.push_back ({ int (options.size ()), _ (choice) });
      describe (controls.choose (_ (field.label), member, options,
                                 std::get<std::int32_t> (field.initial)),
                field);
    };
  choose ("guide_channel", &settings::guide_channel);
  auto *radius = controls.slider ("radius", &settings::radius);
  describe (radius, slider_spec (settings::name, "radius"));
  auto *strength = controls.slider ("strength", &settings::strength);
  describe (strength, slider_spec (settings::name, "strength"));
  choose ("mode", &settings::mode);

  const auto &field = slider_spec (settings::name, "refine_manifolds");
  auto *widget = gtk_check_button_new ();
  auto *check = GTK_CHECK_BUTTON (widget);
  auto *label = gtk_label_new (_ (field.label));
  gtk_label_set_xalign (GTK_LABEL (label), 0);
  gtk_label_set_ellipsize (GTK_LABEL (label), PANGO_ELLIPSIZE_END);
  gtk_check_button_set_child (check, label);
  gtk_accessible_update_property (GTK_ACCESSIBLE (widget),
                                  GTK_ACCESSIBLE_PROPERTY_LABEL,
                                  _ (field.label), -1);
  auto *row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);
  // the row owns pointer gestures so GTK's checkbox click cannot also toggle
  gtk_widget_set_can_target (widget, false);
  gtk_widget_set_hexpand (widget, true);
  gtk_box_append (GTK_BOX (row), widget);
  describe (row, field);
  gtk::attach<field_address> (widget, id, field.key);
  auto panel = controls.content (
      [check] (const settings &p)
        { gtk_check_button_set_active (check, p.refine_manifolds); });
  auto *box = GTK_BOX (panel.widget);
  auto *section = gtk_label_new (C_ ("section", "advanced parameters"));
  gtk_label_set_ellipsize (GTK_LABEL (section), PANGO_ELLIPSIZE_END);
  gtk_box_insert_child_after (box, section, strength);
  gtk_box_insert_child_after (
      box, gtk_separator_new (GTK_ORIENTATION_HORIZONTAL), section);
  gtk_box_append (box, row);

  auto link = std::make_shared<gtk::connection> (gtk::connect (
      check, "toggled",
      [context, id] (GtkCheckButton *button)
        {
          auto current = context.find<settings> (id);
          const bool active = gtk_check_button_get_active (button);
          if (current && current->refine_manifolds != active)
            {
              current->refine_manifolds = active;
              context.actions.send (context.editor.id (),
                                    replace_settings{ id, *current });
            }
        }));
  bind_input (
      row, { .click =
                 [check] (pointer_sample, int count)
               {
                 gtk_widget_grab_focus (GTK_WIDGET (check));
                 gtk_check_button_set_active (
                     check, count == 2
                                ? cacorrectrgb_settings{}.refine_manifolds
                                : !gtk_check_button_get_active (check));
               },
             .scroll =
                 [check] (pointer_sample, double dx, double dy)
               {
                 const double step = std::abs (dx) > std::abs (dy) ? dx : -dy;
                 gtk_widget_grab_focus (GTK_WIDGET (check));
                 if (step != 0)
                   gtk_check_button_set_active (check, step > 0);
                 return true;
               },
             .capture = true });
  bind_input (widget, { .key =
                            [check] (guint key, GdkModifierType mods)
                          {
                            if (mods != 0)
                              return false;
                            switch (key)
                              {
                              case GDK_KEY_Right:
                              case GDK_KEY_KP_Right:
                              case GDK_KEY_Up:
                              case GDK_KEY_KP_Up:
                                gtk_check_button_set_active (check, true);
                                return true;
                              case GDK_KEY_Left:
                              case GDK_KEY_KP_Left:
                              case GDK_KEY_Down:
                              case GDK_KEY_KP_Down:
                                gtk_check_button_set_active (check, false);
                                return true;
                              case GDK_KEY_Return:
                              case GDK_KEY_KP_Enter:
                                gtk_check_button_set_active (
                                    check,
                                    !gtk_check_button_get_active (check));
                                return true;
                              default:
                                return false;
                              }
                          },
                        .capture = true });

  panel.unbind = [row, widget, link, fields = std::move (panel.unbind)]
    {
      *link = {};
      unbind_input (widget);
      unbind_input (row);
      fields ();
    };
  return panel;
}
}
