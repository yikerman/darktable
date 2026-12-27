/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/dither/settings.h"
#include "ui/panels/operation_gui.hpp"

#include <utility>

namespace dt::ops
{
panel_content
dither_panel (const panel_context &context, instance_id id)
{
  auto panel = field_panel (context, id);
  auto update
      = [damping = field_control (panel, "damping")] (const instance &i)
    {
      gtk_widget_set_visible (damping, i.params.as<dither_settings> ().method
                                           == dither_method::random);
    };
  update (present (context.find (id)));
  panel.refresh
      = [refresh = std::move (panel.refresh), update] (const instance &i)
    {
      refresh (i);
      update (i);
    };
  return panel;
}
}
