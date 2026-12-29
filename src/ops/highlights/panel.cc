/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/highlights/settings.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/actions.hpp"
#include "ui/panels/operation_gui.hpp"

#include <glib/gi18n.h>

namespace dt::ops
{
namespace
{
using s = highlights_settings;
constexpr auto buttons = std::to_array<panel_element> (
    { { "combine/button", N_ ("visualize combined segments"),
        panel_element::kind::toggle },
      { "candidating/button", N_ ("visualize candidates"),
        panel_element::kind::toggle },
      { "strength/button", N_ ("visualize recovery"),
        panel_element::kind::toggle },
      { "clip/button", N_ ("visualize clipped highlights"),
        panel_element::kind::toggle } });

struct controls : std::enable_shared_from_this<controls>
{
  panel_context context;
  instance_id id;
  input_kind kind;
  GtkBox *box;
  GtkWidget *method = nullptr;
  GtkToggleButton *active = nullptr;
  highlight_mask mask = highlight_mask::off;
  highlight_method shown = highlight_method::clip;
  std::shared_ptr<canvas_claim> claim{};
  gtk::connections links{};
  bool bound = true;

  controls (const panel_context &context, instance_id id, GtkWidget *widget)
      : context (context), id (id),
        kind (context.editor.current ()->input.kind), box (GTK_BOX (widget))
  {
  }

  void
  clear ()
  {
    mask = highlight_mask::off;
    if (auto *button = std::exchange (active, nullptr))
      gtk_toggle_button_set_active (button, false);
    claim.reset ();
  }

  void
  select (highlight_method mode)
  {
    using enum highlight_method;
    if (method && (shown == inpaint) == (mode == inpaint))
      {
        if (shown != mode)
          clear ();
        shown = mode;
        bauhaus::set_choice (method, int (mode));
        return;
      }
    if (method)
      {
        clear ();
        gtk_box_remove (box, method);
      }
    shown = mode;
    const auto &spec = slider_spec (s::name, "mode");
    std::vector<bauhaus::option> options;
    for (const auto m : { opposed, lch, clip, segments, laplacian, inpaint })
      if (s{ .mode = m }.method (kind) == m
          && (m != inpaint || mode == inpaint))
        options.push_back ({ int (m), _ (spec.choices[int (m)]) });
    method = bauhaus::chooser (
        _ (spec.label), options, int (mode),
        [weak = weak_from_this ()] (int value)
          {
            auto self = weak.lock ();
            if (!self || !self->bound)
              return;
            if (auto p = self->context.find<s> (self->id))
              {
                p->mode = highlight_method (value);
                self->context.actions.send (self->context.editor.id (),
                                            replace_settings{ self->id, *p });
              }
          },
        options.front ().id);
    gtk_widget_set_tooltip_text (method, _ (spec.tooltip));
    gtk::attach<field_address> (method, id, "mode");
    gtk_box_prepend (box, method);
  }

  void
  toggle (GtkToggleButton *button, highlight_mask which)
  {
    if (active == button || !gtk_toggle_button_get_active (button))
      {
        if (active == button)
          clear ();
        return;
      }
    clear ();
    const auto *item = context.find (id);
    if (!item || !item->enabled || !context.take_canvas)
      {
        gtk_toggle_button_set_active (button, false);
        return;
      }
    active = button;
    mask = which;
    claim = context.take_canvas (
        { .view =
              [this] (render_options &options)
            {
              const auto *now = context.find (id);
              if (now && now->enabled && active)
                {
                  options.view = view_of<s> (id, highlights_view{ mask });
                  options.view->monitor_codes = kind == input_kind::linear_raw;
                }
            },
          .ended = [this] { clear (); } });
  }

  void
  button (GtkWidget *slider, highlight_mask which, const char *text)
  {
    auto *widget = gtk_toggle_button_new ();
    gtk_button_set_icon_name (GTK_BUTTON (widget), "view-reveal-symbolic");
    gtk_widget_set_tooltip_text (widget, text);
    gtk_accessible_update_property (GTK_ACCESSIBLE (widget),
                                    GTK_ACCESSIBLE_PROPERTY_LABEL, text, -1);
    gtk_widget_set_margin_end (gtk_widget_get_first_child (slider), 0);
    gtk_box_append (GTK_BOX (slider), widget);
    gtk::attach<field_address> (widget, id,
                                buttons[std::size_t (which) - 1].key);
    links.push_back (gtk::connect (widget, "toggled",
                                   [this, which] (GtkToggleButton *button)
                                     { toggle (button, which); }));
  }
};

panel_content
_build (const panel_context &context, instance_id id, bool quick)
{
  if (context.editor.current ()->input.kind == input_kind::monochrome)
    {
      auto *notice = gtk_label_new (_ ("not applicable"));
      gtk_widget_set_tooltip_text (
          notice, _ ("this module does not work with monochrome RAW files"));
      return { notice };
    }
  auto fields
      = quick ? panel_content{ gtk_box_new (GTK_ORIENTATION_VERTICAL, 4) }
              : field_panel (context, id);
  auto state = std::make_shared<controls> (context, id, fields.widget);
  if (!quick)
    {
      state->button (field_control (fields, "clip"), highlight_mask::clipped,
                     _ ("visualize clipped highlights in a false color "
                        "representation.\nthe effective clipping level also "
                        "depends on the reconstruction method"));
      state->button (field_control (fields, "combine"),
                     highlight_mask::combine,
                     _ ("visualize the combined segments in a false color "
                        "representation"));
      state->button (field_control (fields, "candidating"),
                     highlight_mask::candidating,
                     _ ("visualize segments that are considered to have a "
                        "good candidate in a false color representation"));
      state->button (
          field_control (fields, "strength"), highlight_mask::strength,
          _ ("show the effect that is added to already reconstructed data"));
      auto *focus = gtk_event_controller_focus_new ();
      state->links.push_back (gtk::connect (
          focus, "leave", [ptr = state.get ()] { ptr->clear (); }));
      gtk_widget_add_controller (fields.widget, focus);
    }
  const auto refresh = [state, fields, quick] (const instance &item)
    {
      if (!state->bound)
        return;
      const auto p = item.params.as<s> ();
      const auto mode = p.method (state->kind);
      state->select (mode);
      if (quick)
        return;
      fields.refresh (item);
      const bool guided = mode == highlight_method::laplacian;
      const bool segment = mode == highlight_method::segments;
      const bool recover = segment && p.recovery != rebuild::off;
      if (!item.enabled
          || (!recover && state->mask == highlight_mask::strength))
        state->clear ();
      for (auto *key : { "iterations", "scales", "solid_color" })
        gtk_widget_set_visible (field_control (fields, key), guided);
      for (auto *key : { "combine", "candidating", "recovery" })
        gtk_widget_set_visible (field_control (fields, key), segment);
      gtk_widget_set_visible (field_control (fields, "strength"), recover);
      gtk_widget_set_visible (field_control (fields, "noise_level"),
                              guided || recover);
    };
  refresh (present (context.find (id)));
  panel_content content{ fields.widget,
                         [state, unbind = fields.unbind]
                           {
                             state->bound = false;
                             state->links.clear ();
                             state->clear ();
                             if (unbind)
                               unbind ();
                           },
                         refresh,
                         fields.primary ? fields.primary : fields.widget };
  content.reset = [state] { state->clear (); };
  content.focus = [state] (bool active)
    {
      if (!active)
        state->clear ();
    };
  return content;
}
}

std::span<const panel_element>
highlights_actions ()
{
  return buttons;
}

panel_content
highlights_panel (const panel_context &context, instance_id id)
{
  return _build (context, id, false);
}

panel_content
highlights_quick (const panel_context &context, instance_id id)
{
  return _build (context, id, true);
}
}
