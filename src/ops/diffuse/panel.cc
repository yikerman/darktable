/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/panels/operation_gui.hpp"

#include <array>
#include <glib/gi18n.h>

namespace dt::ops
{
panel_content
diffuse_panel (const panel_context &context, instance_id id)
{
  auto panel = field_panel (context, id);
  const std::array sections{
    std::pair<const char *, const char *>{ C_ ("section", "properties"),
                                           nullptr },
    std::pair{ C_ ("section", "speed (sharpen ↔ diffuse)"), "radius" },
    std::pair{ C_ ("section", "direction"), "fourth" },
    std::pair{ C_ ("section", "edge management"), "anisotropy_fourth" },
    std::pair{ C_ ("section", "diffusion spatiality"),
               "variance_threshold" }
  };
  for (const auto &[label, preceding] : sections)
    {
      auto *heading = gtk_label_new (label);
      gtk_widget_add_css_class (heading, "heading");
      gtk_box_insert_child_after (GTK_BOX (panel.widget), heading,
                                  preceding ? field_control (panel, preceding)
                                            : nullptr);
    }
  return panel;
}
}
