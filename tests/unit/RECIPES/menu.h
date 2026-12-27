/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <gtk/gtk.h>
#include <string_view>

namespace dt::cases
{
inline bool
activate_preset (GtkPopover *popup, std::string_view caption,
                 GMenuModel *model = nullptr)
{
  if (!model)
    model = gtk_popover_menu_get_menu_model (GTK_POPOVER_MENU (popup));
  for (int i = 0; i < g_menu_model_get_n_items (model); ++i)
    {
      g_autoptr (GMenuModel) section
          = g_menu_model_get_item_link (model, i, G_MENU_LINK_SECTION);
      if (section && activate_preset (popup, caption, section))
        return true;
      g_autofree char *label = nullptr;
      if (g_menu_model_get_item_attribute (model, i, G_MENU_ATTRIBUTE_LABEL,
                                           "s", &label)
          && caption == label)
        {
          g_autofree char *action = nullptr;
          g_autoptr (GVariant) target = g_menu_model_get_item_attribute_value (
              model, i, G_MENU_ATTRIBUTE_TARGET, nullptr);
          return g_menu_model_get_item_attribute (
                     model, i, G_MENU_ATTRIBUTE_ACTION, "s", &action)
                 && gtk_widget_activate_action_variant (GTK_WIDGET (popup),
                                                        action, target);
        }
    }
  return false;
}
}
