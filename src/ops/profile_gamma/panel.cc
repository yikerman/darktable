/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/profile_gamma/settings.h"
#include "runtime/analysis.h"
#include "ui/gtk_ffi.hpp"
#include "ui/panels/operation_gui.hpp"

#include <glib/gi18n.h>

namespace dt::ops
{
namespace
{
struct picking
{
  gtk::connections links;
  std::shared_ptr<const valid_edit> pending;
};
}

panel_content
profile_gamma_panel (const panel_context &context, instance_id id)
{
  auto panel = field_panel (context, id);
  auto *box = GTK_BOX (panel.widget);
  auto *linear = field_control (panel, "linear");
  auto *gamma = field_control (panel, "gamma");
  auto *gray = field_control (panel, "grey_point");
  auto *black = field_control (panel, "shadows_range");
  auto *range = field_control (panel, "dynamic_range");
  auto *safety = field_control (panel, "security_factor");
  auto *title = gtk_label_new (C_ ("section", "optimize automatically"));
  gtk_box_insert_child_after (box, title, range);
  auto *tune = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);
  auto *label = gtk_label_new (_ ("auto tune levels"));
  gtk_widget_set_hexpand (label, true);
  gtk_label_set_xalign (GTK_LABEL (label), 0);
  gtk_box_append (GTK_BOX (tune), label);
  gtk_widget_set_tooltip_text (tune,
                               _ ("make an optimization with some guessing"));
  gtk_box_append (box, tune);

  auto state = std::make_shared<picking> ();
  const auto pick
      = [&] (GtkWidget *field, profile_pick target, const char *text)
    {
      auto *button = bauhaus::add_picker (field, text);
      gtk_widget_set_sensitive (button, bool (context.pick_area));
      if (context.pick_area)
        state->links.push_back (gtk::connect (
            button, "clicked",
            [context, id, target, s = state.get ()]
              {
                s->pending = std::make_shared<const valid_edit> (
                    context.editor.current ());
                context.pick_area (
                    id, measurement_space::input_rgb,
                    [context, id, target, weak = std::weak_ptr (s->pending)] (
                        const picker_values &sample)
                      {
                        const auto request = weak.lock ();
                        if (!request || *request != context.editor.current ())
                          return;
                        if (auto p = context.find<profile_gamma_settings> (id))
                          {
                            pick_levels (*p, target, sample);
                            context.actions.send (context.editor.id (),
                                                  replace_settings{ id, *p });
                          }
                      });
              }));
    };
  pick (gray, profile_pick::gray, _ ("pick middle gray luma"));
  pick (black, profile_pick::black, _ ("pick black relative exposure"));
  pick (range, profile_pick::range, _ ("pick dynamic range"));
  pick (tune, profile_pick::levels, _ ("auto tune levels"));
  panel.refresh
      = [=, refresh = std::move (panel.refresh)] (const instance &item)
    {
      state->pending.reset ();
      refresh (item);
      const auto log = item.params.as<profile_gamma_settings> ().mode
                       == transfer_mode::logarithmic;
      for (auto *widget : { gray, black, range, title, safety, tune })
        gtk_widget_set_visible (widget, log);
      for (auto *widget : { linear, gamma })
        gtk_widget_set_visible (widget, !log);
    };
  panel.unbind = [state, unbind = std::move (panel.unbind)]
    {
      state->pending.reset ();
      state->links.clear ();
      unbind ();
    };
  panel.refresh (present (context.find (id)));
  return panel;
}
}
