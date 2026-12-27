/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/sigmoid/settings.h"

#include "ui/bauhaus/controls.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/settings.hpp"
#include "ui/panels/operation_gui.hpp"

#include <glib/gi18n.h>

namespace dt::ops
{
namespace
{
const setting<bool> _primaries{ "plugins/darkroom/sigmoid", "expand_primaries",
                                N_ ("primaries"), false };
const setting<bool> _luminance{ "plugins/darkroom/sigmoid", "expand_values",
                                N_ ("display luminance"), false };

GtkWidget *
_section (const panel_content &panel, settings_store *preferences,
          const setting<bool> &expanded, const char *tip,
          std::initializer_list<const char *> fields, gtk::connections &links)
{
  auto *expander = GTK_EXPANDER (gtk_expander_new (_ (expanded.label)));
  auto *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 4));
  gtk_widget_set_tooltip_text (GTK_WIDGET (expander), tip);
  gtk_expander_set_child (expander, GTK_WIDGET (box));
  for (const auto *key : fields)
    {
      auto *widget = field_control (panel, key);
      auto keep = gtk::hold (widget);
      gtk_box_remove (GTK_BOX (panel.widget), widget);
      gtk_box_append (box, widget);
    }
  gtk_box_append (GTK_BOX (panel.widget), GTK_WIDGET (expander));
  if (preferences)
    {
      gtk_expander_set_expanded (expander, preferences->get (expanded));
      links.push_back (gtk::connect (
          expander, "notify::expanded",
          [preferences, &expanded, expander]
            {
              preferences->set (expanded,
                                bool (gtk_expander_get_expanded (expander)));
            }));
    }
  return GTK_WIDGET (expander);
}
}

panel_content
sigmoid_panel (const panel_context &context, instance_id id)
{
  auto panel = field_panel (context, id);
  auto links = std::make_shared<gtk::connections> ();
  auto *hue = field_control (panel, "hue");
  _section (panel, context.preferences, _luminance,
            _ ("set display black/white targets"), { "black", "white" },
            *links);
  auto *primaries = _section (
      panel, context.preferences, _primaries, _ ("set custom primaries"),
      { "base", "red_inset", "red_rotation", "green_inset", "green_rotation",
        "blue_inset", "blue_rotation", "purity" },
      *links);

  for (const auto *key : { "red_inset", "red_rotation" })
    bauhaus::set_gradient (field_control (panel, key),
                           { { 0, { .8f, .2f, .2f, 1 } } });
  for (const auto *key : { "green_inset", "green_rotation" })
    bauhaus::set_gradient (field_control (panel, key),
                           { { 0, { .2f, .8f, .2f, 1 } } });
  for (const auto *key : { "blue_inset", "blue_rotation" })
    bauhaus::set_gradient (field_control (panel, key),
                           { { 0, { .2f, .2f, .8f, 1 } } });

  const auto show_method = [hue, primaries] (sigmoid_method method)
    {
      const bool per_channel = method == sigmoid_method::per_channel;
      gtk_widget_set_visible (hue, per_channel);
      gtk_widget_set_visible (primaries, per_channel);
    };
  show_method (present (context.find<sigmoid_settings> (id)).method);
  return { panel.widget,
           [unbind = std::move (panel.unbind), links]
             {
               links->clear ();
               unbind ();
             },
           [refresh = std::move (panel.refresh),
            show_method] (const instance &item)
             {
               refresh (item);
               show_method (item.params.as<sigmoid_settings> ().method);
             },
           panel.primary };
}
}
