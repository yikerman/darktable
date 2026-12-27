/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/colorreconstruct/settings.h"
#include "ui/panels/operation_gui.hpp"
#include <glib/gi18n.h>

namespace dt::ops
{
static panel_content
_build (const panel_context &context, instance_id id, bool quick)
{
  if (context.editor.current ()->input.kind == input_kind::monochrome)
    {
      auto *label = gtk_label_new (_ ("not applicable"));
      gtk_widget_set_tooltip_text (
          label, _ ("no highlights reconstruction for monochrome images"));
      return { label };
    }

  auto panel = field_panel (context, id, quick);
  if (quick)
    return panel;
  auto *hue = field_control (panel, "hue");
  bauhaus::set_hue_gradient (hue);
  const auto visibility = [hue] (const instance &item)
    {
      gtk_widget_set_visible (
          hue, item.params.as<colorreconstruct_settings> ().precedence
                   == color_precedence::hue);
    };
  visibility (*context.find (id));
  panel.refresh =
      [refresh = std::move (panel.refresh), visibility] (const instance &item)
    {
      refresh (item);
      visibility (item);
    };
  return panel;
}

panel_content
colorreconstruct_panel (const panel_context &context, instance_id id)
{
  return _build (context, id, false);
}

panel_content
colorreconstruct_quick (const panel_context &context, instance_id id)
{
  return _build (context, id, true);
}
}
