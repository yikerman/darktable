/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/splittoning/settings.h"
#include "ui/panels/operation_gui.hpp"

#include <algorithm>
#include <glib/gi18n.h>
#include <utility>

namespace dt::ops
{
panel_content
splittoning_panel (const panel_context &context, instance_id id)
{
  auto panel = field_panel (context, id);
  add_tint_picker (panel, "shadow_hue", "shadow_saturation",
                   _ ("pick shadow color"), C_ ("section", "shadows"));
  add_tint_picker (panel, "highlight_hue", "highlight_saturation",
                   _ ("pick highlight color"), C_ ("section", "highlights"));
  auto *title = gtk_label_new (C_ ("section", "properties"));
  gtk_label_set_xalign (GTK_LABEL (title), 0);
  gtk_box_insert_child_after (
      GTK_BOX (panel.widget), title,
      gtk_widget_get_prev_sibling (field_control (panel, "balance")));
  auto update
      = [balance = field_control (panel, "balance")] (const instance &item)
    {
      const auto p = item.params.as<splittoning_settings> ();
      bauhaus::set_gradient (balance, { { 0, tint_color (p.shadow_hue) },
                                        { 1, tint_color (p.highlight_hue) } });
    };
  update (present (context.find (id)));
  panel.refresh
      = [refresh = std::move (panel.refresh), update] (const instance &item)
    {
      refresh (item);
      update (item);
    };
  return panel;
}

panel_content
splittoning_quick (const panel_context &context, instance_id id)
{
  auto panel = field_panel (context, id, true);
  add_tint_picker (panel, "shadow_hue", "shadow_saturation",
                   _ ("pick shadow color"));
  return panel;
}
}
