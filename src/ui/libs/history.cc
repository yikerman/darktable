/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/libs/history.hpp"
#include "ui/gui/desktop/input.h"
#include "ui/panels/color_boundary.hpp"

#include <format>
#include <glib/gi18n.h>

namespace dt
{
namespace
{
// consume the modified press before GtkButton starts its own click.
// claiming a second gesture on the same button can still emit clicked
void
_modified_press (GtkWidget *button, GdkModifierType modifier,
                 std::function<void ()> run)
{
  bind_input (button,
              { .capture = true,
                .event = [modifier, run = std::move (run)] (GdkEvent *event)
                  {
                    if (gdk_event_get_event_type (event) != GDK_BUTTON_PRESS
                        || gdk_button_event_get_button (event)
                               != GDK_BUTTON_PRIMARY
                        || !(gdk_event_get_modifier_state (event) & modifier))
                      return false;
                    run ();
                    return true;
                  } });
}

const char *
_switch (bool enabled)
{
  return enabled ? _ ("on") : _ ("off");
}

std::string
_text (const field_spec &field, const field_value &value)
{
  const auto number = [&] (double v)
    {
      return std::format ("{:.{}f}{}", display_value (field, v), field.digits,
                          field.suffix ? field.suffix : "");
    };
  if (auto *v = std::get_if<float> (&value))
    return number (*v);
  if (auto *v = std::get_if<std::int32_t> (&value))
    return field.choices.empty () ? number (*v) : _ (field.choices.at (*v));
  if (auto *v = std::get_if<bool> (&value))
    return _switch (*v);
  if (auto *v = std::get_if<std::string> (&value))
    return *v;
  return {};
}

struct description
{
  std::string title, details;
  const instance *item = nullptr;
  const color_panel *color = nullptr;

  void
  line (const std::string &text)
  {
    if (!details.empty ())
      details += '\n';
    details += text;
  }

  void
  change (const char *name, const std::string &from, const std::string &to)
  {
    line (from == to ? name : std::format ("{}: {} -> {}", name, from, to));
  }

  void
  operation_change (const instance *before, const instance &after)
  {
    const auto &spec = operation (after.params.name);
    std::string label = _ (spec.label);
    if (!after.name.empty ())
      label += " " + after.name;
    if (!item)
      {
        item = &after;
        title = label;
      }
    if (!before || !details.empty ())
      line (label);
    if (before && before->name != after.name)
      change (_ ("instance name"), before->name, after.name);
    if (!before)
      line (after.enabled ? _ ("module enabled") : _ ("module turned off"));
    else if (before->enabled != after.enabled)
      change (_ ("enabled"), _switch (before->enabled),
              _switch (after.enabled));
    for (const auto &field : spec.fields)
      {
        const auto &old
            = before ? before->params.fields.at (field.key) : field.initial;
        const auto &value = after.params.fields.at (field.key);
        if (old != value)
          {
            const auto from = _text (field, old), to = _text (field, value);
            change (_ (field.label), from, to);
          }
      }
    if (!before)
      return;
    if (before->opacity != after.opacity)
      change (_ ("mask opacity"),
              std::format ("{:.2f}%", 100 * before->opacity),
              std::format ("{:.2f}%", 100 * after.opacity));
    if (before->blend_enabled != after.blend_enabled)
      change (_ ("blending"), _switch (before->blend_enabled),
              _switch (after.blend_enabled));
    if (before->mode != after.mode)
      line (_ ("blend mode changed"));
    if (before->blend_ev != after.blend_ev)
      change (_ ("blend fulcrum"), std::format ("{}", before->blend_ev),
              std::format ("{}", after.blend_ev));
    if (before->coverage != after.coverage)
      line (after.coverage ? _ ("mask assigned") : _ ("mask removed"));
    if (before->mask_locked != after.mask_locked)
      line (after.mask_locked ? _ ("mask locked") : _ ("mask unlocked"));
  }
};

description
_describe (const edit &before, const edit &after)
{
  description result;
  if (const auto *panel = changed_colors (before, after))
    {
      result.color = panel;
      result.title = _ (panel->label);
      if (before.color != after.color)
        result.line (_ ("input profile changed"));
      if (before.working != after.working)
        result.line (_ ("working profile changed"));
      if (before.output != after.output
          || before.output_profile != after.output_profile)
        result.line (_ ("output profile changed"));
    }
  for (const auto &item : after.stack)
    if (const auto *old = find_instance (before, item.id);
        !old || *old != item)
      result.operation_change (
          old && old->params.name == item.params.name ? old : nullptr, item);
  for (const auto &item : before.stack)
    if (!find_instance (after, item.id))
      {
        if (result.title.empty ())
          result.title = _ ("remove operation");
        result.line (std::format ("{}: {} {}", _ ("remove operation"),
                                  _ (operation (item.params.name).label),
                                  item.name));
      }
  if (before.masks != after.masks)
    {
      if (result.title.empty ())
        result.title = _ ("mask manager");
      result.line (after.masks.size () > before.masks.size ()
                       ? _ ("a mask was added")
                   : after.masks.size () < before.masks.size ()
                       ? _ ("a mask was removed")
                       : _ ("a mask was changed"));
    }
  if (result.title.empty ())
    {
      result.title = _ ("module order");
      result.line (_ ("module order changed"));
    }
  return result;
}
}

history_panel::history_panel (GtkBox *page,
                              const std::shared_ptr<bound_image> &bound,
                              const module_hooks &hooks,
                              std::function<void (instance_id)> focus,
                              std::function<void (const color_panel &)> colors)
    : image (bound), hooks (hooks), focus (std::move (focus)),
      colors (std::move (colors)),
      list (GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0))),
      scroll (GTK_SCROLLED_WINDOW (gtk_scrolled_window_new ()))
{
  gtk_scrolled_window_set_policy (scroll, GTK_POLICY_NEVER,
                                  GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_max_content_height (scroll, 1000);
  gtk_scrolled_window_set_propagate_natural_height (scroll, true);
  gtk_scrolled_window_set_child (scroll, GTK_WIDGET (list));
  gtk_box_append (page, GTK_WIDGET (scroll));
  auto *bar = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 1));
  if (hooks.create_style)
    {
      auto *style = gtk_button_new_from_icon_name ("document-new-symbolic");
      gtk_widget_set_tooltip_text (
          style, _ ("create a style from the current history stack"));
      links.push_back (gtk::connect (style, "clicked", hooks.create_style));
      gtk_box_append (bar, style);
    }
  auto *compress = gtk_button_new_with_label (_ ("compress history stack"));
  gtk_widget_set_hexpand (compress, true);
  gtk_label_set_ellipsize (
      GTK_LABEL (gtk_button_get_child (GTK_BUTTON (compress))),
      PANGO_ELLIPSIZE_END);
  gtk_widget_set_tooltip_text (
      compress,
      _ ("create a minimal history stack which produces the same image\n"
         "ctrl+click to truncate history to the selected item"));
  const auto reshape = [weak = image] (history_edit change)
    {
      if (auto owner = weak.lock ())
        owner->actions.send (owner->document.editor.id (), change);
    };
  links.push_back (gtk::connect (compress, "clicked", [reshape]
                                   { reshape (history_edit::compress); }));
  _modified_press (compress, GDK_CONTROL_MASK,
                   [reshape] { reshape (history_edit::truncate); });
  gtk_box_append (bar, compress);
  if (hooks.history_layout)
    hooks.history_layout (bar);
  gtk_box_append (page, GTK_WIDGET (bar));
}

void
history_panel::refresh ()
{
  const auto bound = image.lock ();
  const auto &editor = bound->document.editor;
  const auto revisions = editor.revisions ();
  const auto selected = editor.selected ();
  const auto prefix
      = std::ranges::mismatch (rows, revisions, {}, &row::root).in1
        - rows.begin ();
  while (std::ssize (rows) > prefix)
    {
      if (auto *toggle = rows.back ().compare)
        gtk_toggle_button_set_active (toggle, false);
      rows.pop_back ();
      gtk_box_remove (list, gtk_widget_get_first_child (GTK_WIDGET (list)));
    }
  for (std::size_t i = rows.size (); i < revisions.size (); ++i)
    {
      const auto root = revisions[i];
      const auto step = i ? _describe (*editor.before (i), *root)
                          : description{ _ ("original"), {} };
      auto *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0));
      auto title = std::format ("{}   {}", i, step.title);
      auto *button = gtk_toggle_button_new_with_label (title.c_str ());
      auto *label = gtk_button_get_child (GTK_BUTTON (button));
      gtk_label_set_xalign (GTK_LABEL (label), 0);
      gtk_label_set_ellipsize (GTK_LABEL (label), PANGO_ELLIPSIZE_END);
      gtk_widget_add_css_class (button, "flat");
      gtk_widget_set_hexpand (button, true);
      if (!step.details.empty ())
        gtk_widget_set_tooltip_text (button, step.details.c_str ());
      gtk_box_append (box, button);
      if (const auto *item = step.item)
        {
          const auto formats
              = operation (item->params.name).formats (root->input.kind);
          if (!item->enabled || formats.reads != formats.gives)
            {
              auto *mark = gtk_image_new_from_icon_name (
                  item->enabled ? "changes-prevent-symbolic"
                                : "system-shutdown-symbolic");
              gtk_widget_set_tooltip_text (
                  mark, item->enabled ? _ ("always-on module")
                                      : _ ("module turned off"));
              gtk_box_append (box, mark);
              if (!item->enabled)
                gtk_widget_add_css_class (label, "dim-label");
            }
        }
      if (step.item)
        _modified_press (button, GDK_SHIFT_MASK,
                         [show = focus, id = step.item->id] { show (id); });
      else
        _modified_press (button, GDK_SHIFT_MASK,
                         [show = colors, panel = step.color]
                           {
                             if (panel)
                               show (*panel);
                           });
      auto link = gtk::connect (
          button, "clicked",
          [weak = image, root, i] (GtkButton *self)
            {
              if (auto owner = weak.lock ())
                {
                  auto &session = owner->document.editor;
                  owner->actions.send (session.id (),
                                       select_revision{ root, i });
                  gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (self),
                                                session.selected () == i);
                }
            });
      auto *compare = hooks.history_compare ? hooks.history_compare (box, root)
                                            : nullptr;
      rows.push_back (
          { root, GTK_TOGGLE_BUTTON (button), compare, std::move (link) });
      gtk_box_prepend (list, GTK_WIDGET (box));
    }
  for (std::size_t i = 0; i < rows.size (); ++i)
    gtk_toggle_button_set_active (rows[i].select, i == selected);
  // the sidebar scrolls as a whole. do not let a short viewport squeeze
  // the history below a single row
  int height;
  gtk_widget_measure (GTK_WIDGET (list), GTK_ORIENTATION_VERTICAL, -1, &height,
                      nullptr, nullptr, nullptr);
  gtk_scrolled_window_set_min_content_height (
      scroll,
      std::min (height, gtk_scrolled_window_get_max_content_height (scroll)));
  if (selected + 1 == revisions.size ())
    gtk_adjustment_set_value (gtk_scrolled_window_get_vadjustment (scroll), 0);
}
}
