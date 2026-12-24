/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "develop/operation_gui.hpp"
#include "dt_hl_colorize_pick_cpu.h"

#include <HalideBuffer.h>
#include <algorithm>
#include <glib/gi18n.h>
#include <memory>
#include <utility>

namespace dt::ops
{
namespace
{
void _gradient(GtkWidget *slider, float hue)
{
  GdkRGBA end{0, 0, 0, 1};
  gtk_hsv_to_rgb(hue, 1, 1, &end.red, &end.green, &end.blue);
  bauhaus::set_gradient(slider, {{0, {.5f, .5f, .5f, 1}}, {1, end}});
}

struct picker
{
  panel_context context;
  instance_id id;
  // panel refresh can revoke an outstanding pick even when undo keeps its root alive
  std::shared_ptr<edit_session::snapshot> pending;
};

void _pick(GtkButton *, picker *p)
{
  const auto request = p->context.pick;
  p->pending = std::make_shared<edit_session::snapshot>(p->context.editor.current());
  request(p->id, [weak = std::weak_ptr(p->pending), &editor = p->context.editor,
                  &actions = p->context.actions, id = p->id](std::array<float, 3> rgb) {
    auto ticket = weak.lock();
    if(!ticket) return;
    const auto root = std::exchange(*ticket, {});
    if(!root || editor.current() != root) return;
    const auto item = std::ranges::find(root->stack, id, &instance::id);
    auto params = std::get<operation_values>(item->params);
    float hs[2];
    Halide::Runtime::Buffer<float, 1> output(hs, 2);
    if(dt_hl_colorize_pick_cpu(rgb[0], rgb[1], rgb[2], output)) return;
    params.fields.at("hue") = hs[0];
    params.fields.at("saturation") = hs[1];
    actions.send(editor.id(), replace_settings{id, std::move(params)});
  });
}
}

panel_content colorize_panel(const panel_context &context, instance_id id)
{
  auto panel = field_panel(context, id);
  auto *hue = panel.primary;
  auto *saturation = gtk_widget_get_next_sibling(hue);
  bauhaus::set_gradient(hue, {{0, {1, 0, 0, 1}}, {1./6, {1, 1, 0, 1}}, {2./6, {0, 1, 0, 1}},
                              {.5, {0, 1, 1, 1}}, {4./6, {0, 0, 1, 1}}, {5./6, {1, 0, 1, 1}},
                              {1, {1, 0, 0, 1}}});
  _gradient(saturation, gtk_spin_button_get_value(bauhaus::entry(hue)) / 360.);
  auto *button = gtk_button_new_with_label(_("pick color from image"));
  gtk_box_append(GTK_BOX(panel.widget), button);
  gtk_widget_set_sensitive(button, bool(context.pick));
  auto p = std::make_shared<picker>(picker{context, id, {}});
  if(context.pick) g_signal_connect(button, "clicked", G_CALLBACK(_pick), p.get());
  panel.refresh = [refresh = std::move(panel.refresh), saturation, p](const instance &item) {
    p->pending.reset();
    refresh(item);
    _gradient(saturation, std::get<operation_values>(item.params).get("hue"));
  };
  panel.unbind = [unbind = std::move(panel.unbind), button, p] {
    g_signal_handlers_disconnect_by_data(button, p.get());
    p->pending.reset();
    unbind();
  };
  return panel;
}
}
