/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/borders/settings.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/guides.hpp"
#include "ui/panels/operation_gui.hpp"

#include <glib/gi18n.h>

namespace dt::ops
{
namespace
{
using s = borders_settings;
struct named_value
{
  const char *label;
  float value;
};
constexpr named_value aspects[]{ { N_ ("image"), s::image_aspect },
                                 { N_ ("3:1"), 3.f },
                                 { N_ ("95:33"), 95.f / 33 },
                                 { N_ ("CinemaScope 2.39:1"), 2.39f },
                                 { N_ ("2:1"), 2.f },
                                 { N_ ("16:9"), 16.f / 9 },
                                 { N_ ("5:3"), 5.f / 3 },
                                 { N_ ("US Legal 8.5x14"), 14.f / 8.5f },
                                 { N_ ("golden cut"), 1.61803398875f },
                                 { N_ ("16:10"), 1.6f },
                                 { N_ ("3:2 (4x6, 10x15cm)"), 1.5f },
                                 { N_ ("A4"), 297.f / 210 },
                                 { N_ ("DIN"), 1.41421356237f },
                                 { N_ ("7:5"), 1.4f },
                                 { N_ ("4:3"), 4.f / 3 },
                                 { N_ ("US Letter 8.5x11"), 11.f / 8.5f },
                                 { N_ ("14:11"), 14.f / 11 },
                                 { N_ ("5:4 (8x10)"), 1.25f },
                                 { N_ ("square"), 1.f },
                                 { N_ ("constant border"),
                                   s::constant_border } };
constexpr named_value positions[]{ { N_ ("center"), .5f },
                                   { N_ ("1/3"), 1.f / 3 },
                                   { N_ ("3/8"), 3.f / 8 },
                                   { N_ ("5/8"), 5.f / 8 },
                                   { N_ ("2/3"), 2.f / 3 } };

int
_choice (std::span<const named_value> values, float value)
{
  const auto exact = std::ranges::find (values, value, &named_value::value);
  if (exact != values.end ())
    return int (exact - values.begin ());
  const auto near
      = std::ranges::find_if (values, [value] (const auto &v)
                                { return std::abs (v.value - value) < .01f; });
  return int (near - values.begin ());
}

const char *
_frame_disabled (const s &p)
{
  if (p.size <= 0)
    return _ ("increase border size to enable the frame line");
  if (p.horizontal_offset <= 0)
    return _ ("increase horizontal offset to enable the frame line");
  if (p.horizontal_offset >= 1)
    return _ ("decrease horizontal offset to enable the frame line");
  if (p.vertical_offset <= 0)
    return _ ("increase vertical offset to enable the frame line");
  if (p.vertical_offset >= 1)
    return _ ("decrease vertical offset to enable the frame line");
  return nullptr;
}

using rgb = std::array<float, 3>;
struct color_control
{
  GtkWidget *row, *label, *picker;
  GtkColorDialogButton *swatch;
  GdkRGBA shown{};
};

struct controls : std::enable_shared_from_this<controls>
{
  panel_context context;
  instance_id id;
  bool attached = true;
  GtkWidget *aspect = nullptr, *ratio = nullptr, *horizontal = nullptr,
            *vertical = nullptr, *frame_size = nullptr,
            *frame_offset = nullptr;
  color_control border{}, frame{};
  std::optional<gesture> active;
  std::shared_ptr<const edit_session::snapshot> pending;
  gtk::connections links;

  controls (const panel_context &context, instance_id id)
      : context (context), id (id)
  {
  }

  void
  update (auto member, auto value, std::optional<gesture> token = {})
  {
    if (!attached)
      return;
    auto next = context.find<s> (id);
    if (!next || (*next).*member == value)
      return;
    pending.reset ();
    (*next).*member = value;
    context.actions.send (
        context.editor.id (),
        replace_settings{ id, operation_values (*next), token });
  }

  void
  drag_ratio (float s::*member, std::span<const named_value> choices,
              drag_phase phase, double value)
  {
    if (!attached || !context.find (id))
      return;
    if (phase == drag_phase::begin)
      active = context.actions.begin (context.editor.id (), id);
    else if (phase == drag_phase::update)
      {
        if (active)
          {
            const auto i = std::size_t (_choice (choices, float (value)));
            update (member,
                    i < choices.size () ? choices[i].value : float (value),
                    active);
          }
      }
    else if (const auto token = std::exchange (active, {}))
      context.actions.send (context.editor.id (),
                            end_drag{ *token, phase == drag_phase::cancel });
  }

  bauhaus::change
  ratio_change (float s::*member, std::span<const named_value> choices)
  {
    return [weak = weak_from_this (), member, choices] (drag_phase phase,
                                                        double value)
      {
        if (const auto owner = weak.lock ())
          owner->drag_ratio (member, choices, phase, value);
      };
  }

  GtkWidget *
  chooser (const char *label, const char *tip,
           std::span<const named_value> values, float s::*member)
  {
    std::vector<bauhaus::option> options;
    for (const auto &entry : values)
      options.push_back ({ int (options.size ()), _ (entry.label) });
    options.push_back ({ int (options.size ()), _ ("custom...") });
    auto *w = bauhaus::chooser (
        label, options,
        _choice (values, present (context.find<s> (id)).*member),
        [weak = weak_from_this (), values, member] (int index)
          {
            if (const auto owner = weak.lock ();
                owner && std::size_t (index) < values.size ())
              owner->update (member, values[index].value);
          },
        _choice (values, s{}.*member));
    gtk_widget_set_tooltip_text (w, tip);
    return w;
  }

  void
  pick (rgb s::*member)
  {
    if (!attached || !context.find (id))
      return;
    pending = std::make_shared<const edit_session::snapshot> (
        context.editor.current ());
    context.pick (id,
                  [weak = weak_from_this (), ticket = std::weak_ptr (pending),
                   member] (rgb value)
                    {
                      const auto owner = weak.lock ();
                      const auto before = ticket.lock ();
                      if (owner && before
                          && *before == owner->context.editor.current ())
                        {
                          owner->pending.reset ();
                          owner->update (member, value);
                        }
                    });
  }

  void
  add_color (GtkBox *box, color_control &c, rgb s::*member, const char *name,
             const char *title, const char *tip)
  {
    c.row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_box_append (box, c.row);
    c.label = gtk_label_new (name);
    gtk_widget_set_hexpand (c.label, true);
    gtk_label_set_xalign (GTK_LABEL (c.label), 0);
    gtk_box_append (GTK_BOX (c.row), c.label);
    bind_input (c.label, { .double_click = [weak = weak_from_this (),
                                            member] (pointer_sample)
                             {
                               if (const auto owner = weak.lock ())
                                 owner->update (member, s{}.*member);
                             } });
    auto *dialog = gtk_color_dialog_new ();
    gtk_color_dialog_set_title (dialog, title);
    gtk_color_dialog_set_with_alpha (dialog, false);
    c.swatch = GTK_COLOR_DIALOG_BUTTON (gtk_color_dialog_button_new (dialog));
    gtk_accessible_update_property (GTK_ACCESSIBLE (c.swatch),
                                    GTK_ACCESSIBLE_PROPERTY_LABEL, name, -1);
    gtk_widget_set_tooltip_text (GTK_WIDGET (c.swatch), title);
    gtk_box_append (GTK_BOX (c.row), GTK_WIDGET (c.swatch));
    links.push_back (gtk::connect (
        c.swatch, "notify::rgba",
        [weak = weak_from_this (), &c, member]
          {
            if (const auto owner = weak.lock ())
              {
                const auto &selected
                    = *gtk_color_dialog_button_get_rgba (c.swatch);
                if (!gdk_rgba_equal (&selected, &c.shown))
                  owner->update (member, rgb{ selected.red, selected.green,
                                              selected.blue });
              }
          }));
    c.picker = bauhaus::picker_button (tip);
    gtk_widget_set_tooltip_text (c.picker, tip);
    gtk_widget_set_sensitive (c.picker, bool (context.pick));
    gtk_box_append (GTK_BOX (c.row), c.picker);
    if (context.pick)
      links.push_back (gtk::connect (c.picker, "clicked",
                                     [weak = weak_from_this (), member]
                                       {
                                         if (const auto owner = weak.lock ())
                                           owner->pick (member);
                                       }));
  }

  void
  refresh (const s &p)
  {
    pending.reset ();
    bauhaus::set_choice (aspect, _choice (aspects, p.aspect));
    bauhaus::set_value (ratio, std::max (p.aspect, 1.f));
    bauhaus::set_choice (horizontal, _choice (positions, p.horizontal_offset));
    bauhaus::set_choice (vertical, _choice (positions, p.vertical_offset));
    const auto show = [] (color_control &c, rgb v)
      {
        for (auto &channel : v)
          channel = std::clamp (channel, 0.f, 1.f);
        c.shown = { v[0], v[1], v[2], 1 };
        gtk_color_dialog_button_set_rgba (c.swatch, &c.shown);
      };
    show (border, p.color);
    show (frame, p.frame_color);
    const char *why = _frame_disabled (p);
    for (auto *w : { frame_size, frame_offset, frame.row })
      gtk_widget_set_sensitive (w, !why);
    gtk_widget_set_tooltip_text (
        frame_size,
        why ? why
            : _ ("size of the frame line in percent of min border width"));
    gtk_widget_set_tooltip_text (
        frame_offset,
        why ? why : _ ("offset of the frame line beginning on image side"));
    gtk_widget_set_tooltip_text (frame.row, why);
  }

  void
  unbind ()
  {
    bauhaus::set_change (ratio, {});
    attached = false;
    pending.reset ();
    links.clear ();
    unbind_input (border.label);
    unbind_input (frame.label);
    if (const auto token = std::exchange (active, {}))
      context.actions.send (context.editor.id (), end_drag{ *token, true });
  }
};
}

panel_content
borders_panel (const panel_context &context, instance_id id)
{
  auto panel = field_panel (context, id);
  auto state = std::make_shared<controls> (context, id);
  auto *box = GTK_BOX (panel.widget);
  const auto current = present (context.find<s> (id));
  state->aspect = state->chooser (_ ("aspect"),
                                  _ ("select the aspect ratio\n(right-click "
                                     "on slider below to type your own w:h)"),
                                  aspects, &s::aspect);
  gtk_box_insert_child_after (box, state->aspect,
                              field_control (panel, "size"));
  state->ratio = bauhaus::slider (_ ("aspect ratio"), { 1, 3, 0, 1, 2 },
                                  std::max (1.f, current.aspect),
                                  state->ratio_change (&s::aspect, aspects));
  bauhaus::set_change (field_control (panel, "horizontal_offset"),
                       state->ratio_change (&s::horizontal_offset, positions));
  bauhaus::set_change (field_control (panel, "vertical_offset"),
                       state->ratio_change (&s::vertical_offset, positions));
  gtk_widget_set_tooltip_text (
      state->ratio,
      _ ("set the custom aspect ratio\n(right-click to enter number or w:h)"));
  gtk::attach<field_address> (state->ratio, id, "aspect");
  gtk_box_insert_child_after (box, state->ratio, state->aspect);
  state->horizontal = state->chooser (
      _ ("horizontal position"),
      _ ("select the horizontal position ratio\n(right-click on slider below "
         "to type your own x:w)"),
      positions, &s::horizontal_offset);
  gtk_box_insert_child_after (box, state->horizontal,
                              field_control (panel, "orientation"));
  state->vertical
      = state->chooser (_ ("vertical position"),
                        _ ("select the vertical position ratio\n(right-click "
                           "on slider below to type your own y:h)"),
                        positions, &s::vertical_offset);
  gtk_box_insert_child_after (box, state->vertical,
                              field_control (panel, "horizontal_offset"));
  state->frame_size = field_control (panel, "frame_size");
  state->frame_offset = field_control (panel, "frame_offset");
  state->add_color (box, state->border, &s::color, _ ("border color"),
                    _ ("select border color"),
                    _ ("pick border color from image"));
  state->add_color (box, state->frame, &s::frame_color, _ ("frame line color"),
                    _ ("select frame line color"),
                    _ ("pick frame line color from image"));
  if (context.preferences)
    gtk_box_append (box, module_guide_controls (
                             *context.preferences, guide_module::borders,
                             context.redraw_canvas,
                             [weak = std::weak_ptr (state)]
                               {
                                 const auto panel = weak.lock ();
                                 return panel && panel->attached
                                        && panel->context.find (panel->id);
                               }));
  state->refresh (current);
  panel.refresh
      = [state, refresh = std::move (panel.refresh)] (const instance &item)
    {
      refresh (item);
      state->refresh (item.params.as<s> ());
    };
  panel.unbind = [state, unbind = std::move (panel.unbind)]
    {
      state->unbind ();
      unbind ();
    };
  return panel;
}
}
