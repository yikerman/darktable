/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/lowpass/settings.h"
#include "ui/panels/operation_gui.hpp"

namespace dt::ops
{
panel_content
lowpass_panel (const panel_context &context, instance_id id)
{
  auto panel = field_panel (context, id);
  auto *order = field_control (panel, "order");
  auto *algorithm = GTK_DROP_DOWN (field_control (panel, "algorithm"));
  gtk_widget_set_sensitive (order,
                            gtk_drop_down_get_selected (algorithm) == 0);
  panel.refresh
      = [refresh = std::move (panel.refresh), order] (const instance &item)
    {
      refresh (item);
      gtk_widget_set_sensitive (order, std::get<operation_values> (item.params)
                                               .as<lowpass_settings> ()
                                               .algorithm
                                           == lowpass_filter::gaussian);
    };
  return panel;
}
}
