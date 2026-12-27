/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/cacorrect/settings.h"
#include "ui/gtk_ffi.hpp"
#include "ui/panels/operation_gui.hpp"

#include <glib/gi18n.h>

namespace dt::ops
{
panel_content
cacorrect_quick (const panel_context &context, instance_id id)
{
  if (context.editor.current ()->input.kind != input_kind::bayer)
    {
      auto *notice = gtk_label_new (
          _ ("automatic chromatic aberration correction\nonly for Bayer raw "
             "files with 3 color channels"));
      gtk_widget_set_halign (notice, GTK_ALIGN_START);
      gtk_label_set_xalign (GTK_LABEL (notice), 0.f);
      gtk_label_set_ellipsize (GTK_LABEL (notice), PANGO_ELLIPSIZE_END);
      return { notice };
    }
  return field_panel (context, id, true);
}

panel_content
cacorrect_panel (const panel_context &context, instance_id id)
{
  auto panel = cacorrect_quick (context, id);
  if (!panel.primary)
    return panel;
  const auto &field = slider_spec (cacorrect_settings::name, "avoidshift");
  auto *toggle = gtk_check_button_new_with_label (_ (field.label));
  auto *button = GTK_CHECK_BUTTON (toggle);
  gtk_widget_set_tooltip_text (toggle, _ (field.tooltip));
  gtk::attach<field_address> (toggle, id, field.key);
  gtk_box_append (GTK_BOX (panel.widget), toggle);
  const auto sync = [button] (const instance &item)
    {
      gtk_check_button_set_active (
          button, item.params.as<cacorrect_settings> ().avoidshift);
    };
  sync (present (context.find (id)));
  auto links = std::make_shared<gtk::connections> ();
  links->push_back (
      gtk::connect (button, "toggled",
                    [context, id] (GtkCheckButton *self)
                      {
                        auto p = context.find<cacorrect_settings> (id);
                        const bool active = gtk_check_button_get_active (self);
                        if (p && p->avoidshift != active)
                          {
                            p->avoidshift = active;
                            context.actions.send (context.editor.id (),
                                                  replace_settings{ id, *p });
                          }
                      }));
  panel.refresh
      = [sync, refresh = std::move (panel.refresh)] (const instance &item)
    {
      refresh (item);
      sync (item);
    };
  panel.unbind = [links, unbind = std::move (panel.unbind)]
    {
      links->clear ();
      unbind ();
    };
  return panel;
}
}
