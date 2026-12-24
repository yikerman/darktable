/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "develop/operation_gui.hpp"
#include "operation_panels.inc"

#include <algorithm>
#include <cmath>
#include <glib/gi18n.h>
#include <utility>

namespace dt
{
namespace
{
const operation_values &_values(const panel_context &context, instance_id id)
{
  const auto &stack = context.editor.current()->stack;
  return std::get<operation_values>(std::ranges::find(stack, id, &instance::id)->params);
}

struct fields
{
  panel_context context;
  instance_id id;
  std::optional<gesture> active;
  bool attached = true;
  std::vector<std::pair<const field_spec *, GtkWidget *>> widgets;

  void replace(const char *key, field_value value)
  {
    if(!attached) return;
    auto params = _values(context, id);
    params.fields.at(key) = std::move(value);
    if(!valid_operation(params) || context.actions.send(context.editor.id(),
         replace_settings{id, std::move(params), active}) == action_result::rejected)
      refresh(_values(context, id));
  }

  void drag(const field_spec &field, drag_phase phase, double value)
  {
    if(!attached) return;
    const auto session = context.editor.id();
    if(phase == drag_phase::begin) active = context.actions.begin(session, id);
    else if(active && phase == drag_phase::update)
    {
      value /= field.display_scale;
      if(std::holds_alternative<float>(field.initial)) replace(field.key, float(value));
      else replace(field.key, std::int32_t(std::lround(value)));
    }
    else if(active)
    {
      const auto ending = std::exchange(active, {});
      context.actions.send(session, end_drag{*ending, phase == drag_phase::cancel});
    }
  }

  void refresh(const operation_values &params)
  {
    for(const auto &[spec, widget] : widgets)
    {
      const auto &v = params.fields.at(spec->key);
      if(!spec->choices.empty()) bauhaus::set_choice(widget, std::get<std::int32_t>(v));
      else if(auto *b = std::get_if<bool>(&v)) bauhaus::set_choice(widget, int(*b));
      else if(auto *i = std::get_if<std::int32_t>(&v)) bauhaus::set_value(widget, *i * spec->display_scale);
      else bauhaus::set_value(widget, std::get<float>(v) * spec->display_scale);
    }
  }

  void unbind()
  {
    attached = false;
    if(active)
    {
      const auto ending = std::exchange(active, {});
      context.actions.send(context.editor.id(), end_drag{*ending, true});
    }
    for(const auto &[spec, widget] : widgets)
      if(spec->choices.empty() && !std::holds_alternative<bool>(spec->initial))
        bauhaus::set_change(widget, {});
  }
};
}

panel_content field_panel(const panel_context &context, instance_id id, bool quick)
{
  const auto &params = _values(context, id);
  const auto &spec = operation(params.name);
  auto owner = std::make_shared<fields>(fields{context, id, {}, true, {}});
  auto *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
  for(const auto &field : spec.fields)
  {
    GtkWidget *widget;
    const bool flag = std::holds_alternative<bool>(field.initial);
    if(flag || !field.choices.empty())
    {
      std::vector<bauhaus::option> options;
      if(flag) options = {{0, _("off")}, {1, _("on")}};
      else
        for(const auto *name : field.choices) options.push_back({int(options.size()), _(name)});
      const auto current = flag ? int(params.get<bool>(field.key)) : params.get<std::int32_t>(field.key);
      auto *label = gtk_label_new(_(field.label));
      gtk_label_set_xalign(GTK_LABEL(label), 0);
      gtk_box_append(GTK_BOX(box), label);
      widget = bauhaus::chooser(_(field.label), options, current, [owner, key = field.key, flag](int value) {
        owner->replace(key, flag ? field_value(bool(value)) : field_value(std::int32_t(value)));
      });
    }
    else
    {
      const auto *f = std::get_if<float>(&field.initial);
      const auto *i = std::get_if<std::int32_t>(&field.initial);
      if(!f && !i) continue;
      const double reset = f ? double(*f) : *i;
      const double value = f ? double(params.get(field.key)) : params.get<std::int32_t>(field.key);
      const auto scale = field.display_scale;
      const bauhaus::limits range{field.min * scale, field.max * scale, field.step * scale,
                                  reset * scale, field.digits};
      widget = bauhaus::slider(_(field.label), range, value * scale,
                               [owner, &field](drag_phase phase, double v) { owner->drag(field, phase, v); });
    }
    if(field.tooltip) gtk_widget_set_tooltip_text(widget, _(field.tooltip));
    gtk_box_append(GTK_BOX(box), widget);
    owner->widgets.emplace_back(&field, widget);
    if(quick) break;
  }
  return {box, [owner] { owner->unbind(); }, [owner](const instance &item) {
    owner->refresh(std::get<operation_values>(item.params));
  }, gtk_widget_get_first_child(box)};
}

void append_operation_panels(std::vector<panel_definition> &panels)
{
  for(const auto *spec : operations())
  {
    auto build = _builder(spec->name);
    if(!build) build = [](const panel_context &context, instance_id id) { return field_panel(context, id); };
    panels.push_back({spec->name, spec->label, nullptr, build,
        [](const panel_context &c, instance_id id) -> settings { return defaults(_values(c, id).name); },
        [](const panel_context &c, instance_id id) { return field_panel(c, id, true); }});
  }
}
}
