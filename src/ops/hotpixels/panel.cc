/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/hotpixels/panel.hpp"
#include "ops/hotpixels/settings.h"
#include "ui/gtk_ffi.hpp"
#include "ui/panels/operation_gui.hpp"

#include <glib/gi18n.h>

namespace dt::ops
{
static GtkCheckButton *
_toggle (const panel_context &context, instance_id id, const char *key,
         bool hotpixels_settings::*member, gtk::connections &links)
{
  const auto &field = slider_spec (hotpixels_settings::name, key);
  auto *widget = gtk_check_button_new ();
  auto *button = GTK_CHECK_BUTTON (widget);
  auto *label = gtk_label_new (_ (field.label));
  gtk_label_set_xalign (GTK_LABEL (label), 0);
  gtk_label_set_ellipsize (GTK_LABEL (label), PANGO_ELLIPSIZE_END);
  gtk_check_button_set_child (button, label);
  gtk_accessible_update_property (GTK_ACCESSIBLE (widget),
                                  GTK_ACCESSIBLE_PROPERTY_LABEL,
                                  _ (field.label), -1);
  gtk::attach<field_address> (widget, id, key);
  links.push_back (
      gtk::connect (button, "toggled",
                    [context, id, member] (GtkCheckButton *self)
                      {
                        auto p = context.find<hotpixels_settings> (id);
                        const bool active = gtk_check_button_get_active (self);
                        if (p && (*p).*member != active)
                          {
                            (*p).*member = active;
                            context.actions.send (context.editor.id (),
                                                  replace_settings{ id, *p });
                          }
                      }));
  return button;
}

GtkWidget *
hotpixels_unavailable ()
{
  return gtk_label_new (
      _ ("hot pixel correction\nonly works for raw images."));
}

void
hotpixels_reading (GtkWidget *panel, std::optional<std::uint32_t> count)
{
  const auto label = gtk::attached<GtkLabel *> (panel);
  if (!label)
    return;
  if (count)
    {
      g_autofree char *text = g_strdup_printf (
          ngettext ("fixed %d pixel", "fixed %d pixels", *count),
          static_cast<int> (*count));
      gtk_label_set_text (*label, text);
    }
  else
    gtk_label_set_text (*label, "");
}

panel_content
hotpixels_panel (const panel_context &context, instance_id id)
{
  if (context.editor.current ()->input.kind == input_kind::rgb)
    return { hotpixels_unavailable () };

  auto fields = field_panel (context, id);
  auto *panel = fields.widget;
  auto *box = GTK_BOX (panel);
  auto links = std::make_shared<gtk::connections> ();
  auto *permissive = _toggle (context, id, "permissive",
                              &hotpixels_settings::permissive, *links);
  gtk_box_append (box, GTK_WIDGET (permissive));

  auto *row = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4));
  auto *mark = _toggle (context, id, "markfixed",
                        &hotpixels_settings::markfixed, *links);
  gtk_widget_set_hexpand (GTK_WIDGET (mark), true);
  gtk_box_append (row, GTK_WIDGET (mark));
  auto *count = gtk_label_new (nullptr);
  gtk_box_append (row, count);
  gtk_box_append (box, GTK_WIDGET (row));
  gtk::attach<GtkLabel *> (panel, GTK_LABEL (count));

  const auto sync = [permissive, mark] (const instance &item)
    {
      const auto p = item.params.as<hotpixels_settings> ();
      gtk_check_button_set_active (permissive, p.permissive);
      gtk_check_button_set_active (mark, p.markfixed);
    };
  sync (present (context.find (id)));
  fields.refresh = [panel, refresh = std::move (fields.refresh),
                    sync] (const instance &item)
    {
      hotpixels_reading (panel, {});
      refresh (item);
      sync (item);
    };
  fields.unbind = [panel, unbind = std::move (fields.unbind), links]
    {
      links->clear ();
      hotpixels_reading (panel, {});
      gtk::detach<GtkLabel *> (panel);
      unbind ();
    };
  fields.reading = [panel] (const typed_settings *value)
    {
      hotpixels_reading (panel,
                         value ? std::optional (value->as<std::uint32_t> ())
                               : std::nullopt);
    };
  return fields;
}
}
