/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/panels/operation_gui.hpp"
#include "dt_hl_colorize_pick_cpu.h"
#include "operation_panels.inc"
#include "runtime/frame_output.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/module_defaults.hpp"

#include <HalideBuffer.h>
#include <algorithm>
#include <cmath>
#include <glib/gi18n.h>
#include <list>
#include <utility>

namespace dt
{
std::optional<edit_projection>
project_control (const canvas_frame &frame, const edit_session &editor,
                 instance_id id)
{
  if (!frame.original)
    return {};
  // place a dormant control in the stack being shown, even during its
  // first gesture when a preview may already have enabled the operation
  return project_instance (frame.image->frame->projection,
                           *frame.image->request, id, editor.control (id));
}

std::optional<edit_projection>
project_control (const canvas_frame &frame, const panel_context &context,
                 instance_id id)
{
  return project_control (frame, context.editor, id);
}

bool
same_control_input (const canvas_frame &frame, const edit_session &editor,
                    instance_id id)
{
  const auto *op = editor.control (id);
  if (!op || !frame.original)
    return false;
  const auto &request = *frame.image->request;
  return same_control_input (request.closure.root, editor.accepted (), *op,
                             request.options);
}

namespace
{
struct fields;
struct tint_picker
{
  fields &owner;
  const char *hue, *saturation;
  GtkWidget *slider, *button;
  GtkColorDialogButton *swatch;
  tint_transfer sample_transfer;
  GdkRGBA shown{};
  gtk::connections links{};

  void apply (std::array<float, 3> rgb, tint_transfer transfer);

  void
  refresh (const operation_values &values)
  {
    const float h = values.get (hue);
    if (slider)
      bauhaus::set_gradient (
          slider, { { 0, { .2f, .2f, .2f, 1 } }, { 1, tint_color (h) } });
    if (swatch)
      {
        shown = tint_color (h, values.get (saturation));
        gtk_color_dialog_button_set_rgba (swatch, &shown);
      }
  }
};

struct fields
{
  panel_context context;
  instance_id id;
  std::optional<gesture> active;
  bool attached = true;
  std::vector<std::pair<const field_spec *, GtkWidget *>> widgets;
  std::list<tint_picker> tints{};
  std::shared_ptr<const valid_edit> pending{};

  void
  replace (const char *key, field_value value)
  {
    const auto *now = attached ? context.find<operation_values> (id) : nullptr;
    if (!now)
      return;
    auto params = *now;
    params.patch ({ { key, std::move (value) } });
    if (!valid_operation (params)
        || context.actions.send (
               context.editor.id (),
               replace_settings{ id, std::move (params), active })
               == action_result::rejected)
      if (const auto *kept = context.find<operation_values> (id))
        refresh (*kept);
  }

  void
  drag (const field_spec &field, drag_phase phase, double value)
  {
    if (!attached)
      return;
    const auto session = context.editor.id ();
    if (phase == drag_phase::begin)
      active = context.actions.begin (session, id);
    else if (active && phase == drag_phase::update)
      {
        value /= field.display_scale;
        if (std::holds_alternative<float> (field.initial))
          replace (field.key, float (value));
        else
          replace (field.key, std::int32_t (std::lround (value)));
      }
    else if (const auto ending = std::exchange (active, {}))
      {
        context.actions.send (
            session, end_drag{ *ending, phase == drag_phase::cancel });
      }
  }

  void
  refresh (const operation_values &params)
  {
    pending.reset ();
    for (auto &tint : tints)
      tint.refresh (params);
    for (const auto &[spec, widget] : widgets)
      {
        const auto &v = params.fields.at (spec->key);
        if (!spec->choices.empty ())
          bauhaus::set_choice (widget, std::get<std::int32_t> (v));
        else if (auto *b = std::get_if<bool> (&v))
          bauhaus::set_choice (widget, int (*b));
        else if (auto *i = std::get_if<std::int32_t> (&v))
          bauhaus::set_value (widget, display_value (*spec, *i));
        else
          bauhaus::set_value (widget,
                              display_value (*spec, std::get<float> (v)));
      }
  }

  void
  unbind ()
  {
    for (const auto &[spec, widget] : widgets)
      if (spec->choices.empty ()
          && !std::holds_alternative<bool> (spec->initial))
        bauhaus::set_change (widget, {});
    attached = false;
    pending.reset ();
    for (auto &tint : tints)
      {
        if (context.cancel_pick)
          context.cancel_pick (tint.button);
        tint.links.clear ();
      }
    if (const auto ending = std::exchange (active, {}))
      context.actions.send (context.editor.id (), end_drag{ *ending, true });
  }
};

fields &
_fields (const panel_content &panel)
{
  return **gtk::attached<std::shared_ptr<fields>> (panel.widget);
}

void
tint_picker::apply (std::array<float, 3> rgb, tint_transfer transfer)
{
  float hs[2];
  Halide::Runtime::Buffer<float, 1> output (hs, 2);
  if (dt_hl_colorize_pick_cpu (rgb[0], rgb[1], rgb[2],
                               transfer == tint_transfer::srgb, output))
    return;
  const auto *now = owner.context.find<operation_values> (owner.id);
  if (!now)
    return;
  auto params = *now;
  if (params.get (hue) == hs[0] && params.get (saturation) == hs[1])
    {
      if (swatch)
        gtk_color_dialog_button_set_rgba (swatch, &shown);
      return;
    }
  params.fields.at (hue) = hs[0];
  params.fields.at (saturation) = hs[1];
  owner.context.actions.send (
      owner.context.editor.id (),
      replace_settings{ owner.id, std::move (params) });
}

void
_pick (tint_picker *p)
{
  auto &owner = p->owner;
  const auto *item = owner.context.find (owner.id);
  if (!item)
    return;
  const auto space = operation (item->params.name).model == color_model::lab
                         ? measurement_space::linear_rec709
                         : measurement_space::working;
  owner.context.arm ({ .button = p->button,
                       .id = owner.id,
                       .space = space,
                       .extent = sample_extent::point,
                       .canceled = [&owner] { owner.pending.reset (); } },
                     owner.pending, [p] (const picked_colors &sample)
                       { p->apply (sample.input.mean, p->sample_transfer); });
}

void
_choose (GtkColorDialogButton *button, tint_picker *p)
{
  const auto *rgba = gtk_color_dialog_button_get_rgba (button);
  if (!gdk_rgba_equal (rgba, &p->shown))
    p->apply ({ rgba->red, rgba->green, rgba->blue }, tint_transfer::direct);
}
}

void
set_filename_labels (GtkDropDown *files)
{
  gtk::owned<GtkListItemFactory> labels (gtk_signal_list_item_factory_new ());
  gtk::on (labels.get (), "bind",
           [] (GtkListItemFactory *, GtkListItem *item)
             {
               const auto *text = gtk_string_object_get_string (
                   GTK_STRING_OBJECT (gtk_list_item_get_item (item)));
               auto *label = gtk_label_new (text);
               gtk_label_set_ellipsize (GTK_LABEL (label),
                                        PANGO_ELLIPSIZE_MIDDLE);
               gtk_label_set_xalign (GTK_LABEL (label), 1);
               gtk_widget_set_hexpand (label, true);
               gtk_list_item_set_child (item, label);
             });
  gtk_drop_down_set_factory (files, labels.get ());
}

GtkWidget *
field_control (const panel_content &panel, const char *key)
{
  for (const auto &[field, widget] : _fields (panel).widgets)
    if (field->key == std::string_view (key))
      return widget;
  return nullptr;
}

GdkRGBA
tint_color (float hue, float saturation)
{
  // the swatch displays the chosen HSL tint at half lightness
  GdkRGBA color{ 0, 0, 0, 1 };
  const float v = .5f * (1 + saturation);
  gtk_hsv_to_rgb (hue, saturation / v, v, &color.red, &color.green,
                  &color.blue);
  return color;
}

void
add_tint_picker (const panel_content &panel, const char *hue,
                 const char *saturation, const char *label,
                 const char *section, tint_transfer transfer)
{
  auto &owner = _fields (panel);
  auto *h = field_control (panel, hue);
  auto *s = field_control (panel, saturation);
  bauhaus::set_hue_gradient (h);
  auto *button = bauhaus::add_picker (h, label);
  gtk_widget_set_sensitive (button, bool (owner.context.pick_area));
  GtkColorDialogButton *swatch = nullptr;
  if (section)
    {
      auto *chooser = gtk_color_dialog_new ();
      gtk_color_dialog_set_title (chooser, _ ("select tone color"));
      gtk_color_dialog_set_with_alpha (chooser, false);
      swatch = GTK_COLOR_DIALOG_BUTTON (gtk_color_dialog_button_new (chooser));
      gtk_accessible_update_property (
          GTK_ACCESSIBLE (swatch), GTK_ACCESSIBLE_PROPERTY_LABEL, label, -1);
      auto *row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4);
      auto *sliders = gtk_box_new (GTK_ORIENTATION_VERTICAL, 4);
      auto *title = gtk_label_new (section);
      gtk_label_set_xalign (GTK_LABEL (title), 0);
      gtk_box_insert_child_after (GTK_BOX (panel.widget), title, s);
      gtk_box_insert_child_after (GTK_BOX (panel.widget), row, title);
      for (auto *widget : { h, s })
        {
          auto keep = gtk::hold (widget);
          gtk_box_remove (GTK_BOX (panel.widget), widget);
          gtk_box_append (GTK_BOX (sliders), widget);
        }
      gtk_box_append (GTK_BOX (row), sliders);
      gtk_box_append (GTK_BOX (row), GTK_WIDGET (swatch));
    }
  auto &picker = owner.tints.emplace_back (owner, hue, saturation, s, button,
                                           swatch, transfer);
  picker.refresh (present (owner.context.find<operation_values> (owner.id)));
  if (owner.context.pick_area)
    picker.links.push_back (
        gtk::connect (button, "clicked", [p = &picker] { _pick (p); }));
  if (swatch)
    picker.links.push_back (gtk::connect (
        swatch, "notify::rgba", [p = &picker] (GtkColorDialogButton *chosen)
          { _choose (chosen, p); }));
}

panel_content
field_panel (const panel_context &context, instance_id id, bool quick)
{
  const auto &params = present (context.find<operation_values> (id));
  const auto &spec = operation (params.name);
  const auto initial = module_defaults (context, params.name, id);
  auto owner = std::make_shared<fields> (fields{ context, id, {}, true, {} });
  auto *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 4);
  gtk::attach<std::shared_ptr<fields>> (box, owner);
  for (const auto &field : spec.fields)
    {
      if (field.hidden)
        continue;
      GtkWidget *widget;
      const bool flag = std::holds_alternative<bool> (field.initial);
      if (flag || !field.choices.empty ())
        {
          std::vector<bauhaus::option> options;
          if (flag)
            options = { { 0, _ ("off") }, { 1, _ ("on") } };
          else
            for (const auto *name : field.choices)
              options.push_back ({ int (options.size ()), _ (name) });
          const auto current = flag ? int (params.get<bool> (field.key))
                                    : params.get<std::int32_t> (field.key);
          widget = bauhaus::chooser (
              _ (field.label), options, current,
              [owner, key = field.key, flag] (int value)
                {
                  owner->replace (key,
                                  flag ? field_value (bool (value))
                                       : field_value (std::int32_t (value)));
                },
              flag ? int (initial.get<bool> (field.key))
                   : initial.get<std::int32_t> (field.key));
        }
      else
        {
          const auto *f = std::get_if<float> (&field.initial);
          const auto *i = std::get_if<std::int32_t> (&field.initial);
          if (!f && !i)
            continue;
          const double value = f ? double (params.get (field.key))
                                 : params.get<std::int32_t> (field.key);
          auto range = field_limits (field);
          range.reset = display_value (
              field, f ? double (initial.get (field.key))
                       : initial.get<std::int32_t> (field.key));
          widget = bauhaus::slider (
              _ (field.label), range, display_value (field, value),
              [owner, &field] (drag_phase phase, double v)
                { owner->drag (field, phase, v); });
        }
      if (field.tooltip)
        gtk_widget_set_tooltip_text (widget, _ (field.tooltip));
      gtk_box_append (GTK_BOX (box), widget);
      gtk::attach<field_address> (widget, id, field.key);
      owner->widgets.emplace_back (&field, widget);
      if (quick)
        break;
    }
  if (quick && owner->widgets.empty ())
    {
      auto discard = gtk::hold (box);
      return {};
    }
  return { box,
           [owner, box]
             {
               gtk::detach<std::shared_ptr<fields>> (box);
               owner->unbind ();
             },
           [owner] (const instance &item) { owner->refresh (item.params); },
           gtk_widget_get_first_child (box) };
}

void
append_operation_panels (std::vector<panel_definition> &panels)
{
  for (const auto *spec : operations ())
    {
      if (std::ranges::contains (panels, std::string_view (spec->name),
                                 &panel_definition::name))
        continue;
      auto build = _builder (spec->name);
      if (!build)
        build = [] (const panel_context &context, instance_id id)
          { return field_panel (context, id); };
      auto quick = _quick_builder (spec->name);
      if (!quick)
        quick = [] (const panel_context &c, instance_id id)
          { return field_panel (c, id, true); };
      panels.push_back (
          { spec->name, spec->label, build,
            [] (const panel_context &c, instance_id id) -> settings
              {
                return module_defaults (c, present (c.find (id)).params.name,
                                        id);
              },
            quick });
    }
}
}
