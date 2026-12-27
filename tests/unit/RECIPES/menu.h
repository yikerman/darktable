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
activate_preset (GtkPopover *popup, std::string_view caption)
{
  auto *model = gtk_popover_menu_get_menu_model (GTK_POPOVER_MENU (popup));
  for (int i = 0; i < g_menu_model_get_n_items (model); ++i)
    {
      g_autofree char *label = nullptr;
      if (g_menu_model_get_item_attribute (model, i, G_MENU_ATTRIBUTE_LABEL,
                                           "s", &label)
          && caption == label)
        return gtk_widget_activate_action (GTK_WIDGET (popup),
                                           "prompt.activate", "u", guint (i));
    }
  return false;
}
}
