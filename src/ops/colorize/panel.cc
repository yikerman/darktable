/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/panels/operation_gui.hpp"

#include <glib/gi18n.h>

namespace dt::ops
{
panel_content
colorize_panel (const panel_context &context, instance_id id)
{
  auto panel = field_panel (context, id);
  add_tint_picker (panel, "hue", "saturation", _ ("pick color from image"),
                   nullptr, tint_transfer::srgb);
  return panel;
}

panel_content
colorize_quick (const panel_context &context, instance_id id)
{
  auto panel = field_panel (context, id, true);
  add_tint_picker (panel, "hue", "saturation", _ ("pick color from image"),
                   nullptr, tint_transfer::srgb);
  return panel;
}
}
