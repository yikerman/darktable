/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/masks/editor.hpp"
#include <algorithm>
#include <cmath>

namespace dt
{
void
mask_editor::place (GtkBox *host, GtkBox *stage, GtkOverlay *surface,
                    action hide)
{
  page = host;
  this->stage = stage;
  this->surface = surface;
  this->hide = std::move (hide);
  links.push_back (gtk::connect (page, "map",
                                 [this]
                                   {
                                     relocate ();
                                     take_canvas ();
                                   }));
  links.push_back (gtk::connect (page, "unmap",
                                 [this]
                                   {
                                     cancel ();
                                     place_later
                                         = gtk::idle ([this] { relocate (); });
                                   }));
  if (surface)
    mount_dock ();
  configure ();
  refresh ();
}

void
mask_editor::configure ()
{
  const bool previous_color = false_color;
  if (preferences)
    {
      false_color = preferences->get (masks::channel_display);
      const auto next = masks::placement (preferences->get (masks::position));
      const bool changed = next != position;
      position = next;
      always = preferences->get (masks::always);
      right = preferences->get (masks::side);
      show_handle = preferences->get (masks::handle_visible);
      width = preferences->get (masks::dock_width);
      focused_row = preferences->get (masks::focus_row);
      show_notes = preferences->get (masks::notes);
      defaults.sticky = !preferences->get (masks::forget_opacity);
      reset_opacity ();
      if (position != masks::placement::canvas || always)
        folded_by_reset = false;
      expanded = !folded_by_reset && !preferences->get (masks::folded)
                 && (position != masks::placement::embedded
                     || (item () && mask_active (*item ())));
      if (changed && position != masks::placement::utility && hide)
        hide ();
      if (position == masks::placement::utility && expanded)
        reveal ();
    }
  relocate ();
  if (previous_color != false_color && channel && claim && claim->active ())
    claim->render ();
}

void
mask_editor::move_panel (masks::placement next)
{
  position = next;
  if (preferences)
    preferences->set (masks::position, int (position));
  if (position != masks::placement::utility && hide)
    hide ();
  fold (false);
}

void
mask_editor::fold_unmasked ()
{
  const auto *op = item ();
  if (position != masks::placement::canvas || always || !expanded
      || (op && mask_active (*op)))
    return;
  folded_by_reset = true;
  expanded = false;
  relocate ();
}

void
mask_editor::fold (bool folded)
{
  folded_by_reset = false;
  expanded = !folded;
  if (preferences)
    preferences->set (masks::folded, folded);
  if (position == masks::placement::utility)
    {
      if (!folded)
        reveal ();
      else if (hide)
        hide ();
    }
  relocate ();
}

void
mask_editor::sides (bool left, bool right)
{
  const std::array visible{ left, right };
  if (visible_sides != visible)
    {
      visible_sides = visible;
      if (dock && always)
        configure_dock ();
    }
}

void
mask_editor::close_options ()
{
  options_links.clear ();
  if (options_popup)
    {
      gtk_popover_popdown (options_popup.get ());
      gtk_widget_unparent (GTK_WIDGET (options_popup.get ()));
      options_popup.reset ();
    }
}

void
mask_editor::options (GtkWidget *anchor)
{
  close_options ();
  options_popup = gtk::hold (GTK_POPOVER (gtk_popover_new ()));
  auto *pop = options_popup.get ();
  gtk_widget_set_parent (GTK_WIDGET (pop), anchor);
  auto *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 3));
  gtk_widget_set_size_request (GTK_WIDGET (box), 340, -1);
  gtk_popover_set_child (pop, GTK_WIDGET (box));
  gtk_box_append (box, gtk_label_new (_ ("interface options")));
  auto check = [&] (const setting<bool> &key, bool &value, action apply,
                    bool inverted = false)
    {
      auto *w
          = GTK_CHECK_BUTTON (gtk_check_button_new_with_label (_ (key.label)));
      gtk_widget_set_name (GTK_WIDGET (w), key.key);
      gtk_check_button_set_active (w, value);
      options_links.push_back (
          gtk::connect (w, "toggled",
                        [this, w, &key, &value, apply, inverted]
                          {
                            value = gtk_check_button_get_active (w);
                            if (preferences)
                              preferences->set (key, value != inverted);
                            apply ();
                          }));
      gtk_box_append (box, GTK_WIDGET (w));
      return GTK_WIDGET (w);
    };
  auto *fixed = check (masks::always, always, [this] { relocate (); });
  auto *handle_choice
      = check (masks::handle_visible, show_handle, [this] { relocate (); });
  auto *module = check (masks::focus_row, focused_row, [this] { update (); });
  const auto sync = [this, fixed, handle_choice, module]
    {
      gtk_widget_set_visible (fixed, position == masks::placement::canvas);
      gtk_widget_set_visible (handle_choice,
                              position == masks::placement::canvas && !always);
      gtk_widget_set_visible (module, position != masks::placement::embedded);
    };
  options_links.push_back (gtk::connect (fixed, "toggled", sync));
  auto life = std::make_shared<int> (0);
  options_links.push_back (
      gtk::connect (anchor, "unmap", [this, life] { close_options (); }));
  std::vector<bauhaus::option> choices;
  for (const auto &c : masks::position.choices)
    if (c.value != int (masks::placement::canvas) || surface)
      choices.push_back ({ c.value, _ (c.label) });
  auto *select
      = bauhaus::chooser (_ ("panel position"), choices, int (position),
                          [this, sync, weak = std::weak_ptr (life)] (int next)
                            {
                              if (weak.expired ())
                                return;
                              move_panel (masks::placement (next));
                              if (!weak.expired ())
                                sync ();
                            });
  gtk_widget_set_name (select, "masks_panel_position");
  gtk_box_prepend (box, select);
  sync ();
  std::vector<bauhaus::option> layouts;
  std::vector<std::string> ids;
  int selected = -1;
  for (const auto &p : library.presets)
    {
      if (p.id == default_layout)
        selected = ids.size ();
      layouts.push_back ({ int (ids.size ()), p.name });
      ids.push_back (p.id);
    }
  if (!ids.empty ())
    {
      auto *layout = bauhaus::chooser (
          _ ("default layout for new masks"), layouts, std::max (0, selected),
          [this, ids = std::move (ids), weak = std::weak_ptr (life)] (int next)
            {
              if (weak.expired ())
                return;
              default_layout = ids.at (next);
              if (preferences)
                preferences->set_text ("plugins/darkroom/masks",
                                       "default_group_preset", default_layout);
            });
      gtk_box_append (box, layout);
    }
  check (
      masks::forget_opacity, defaults.sticky, [this] { reset_opacity (); },
      true);
  check (masks::notes, show_notes, [this] { update (); });
  gtk_popover_popup (pop);
}

void
mask_editor::mount_dock ()
{
  dock = gtk::hold (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0));
  gtk_widget_set_name (dock.get (), "masks-docked-panel");
  gtk_widget_add_css_class (dock.get (), "sidebar");
  handle = gtk_button_new ();
  gtk_widget_add_css_class (handle, "flat");
  gtk_widget_set_tooltip_text (
      handle, _ ("drag to resize, click to fold the mask panel"));
  gtk_box_append (GTK_BOX (dock.get ()), handle);
  auto *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 1));
  gtk_widget_set_hexpand (GTK_WIDGET (box), true);
  gtk_box_append (GTK_BOX (dock.get ()), GTK_WIDGET (box));
  title = gtk_button_new_with_label (_ ("blend mask"));
  gtk_widget_add_css_class (title, "flat");
  gtk_widget_set_name (title, "fold-masks");
  gtk_box_append (box, title);
  links.push_back (gtk::connect (title, "clicked", [this] { fold (true); }));
  bind_input (title,
              { .secondary = [this] (pointer_sample) { options (title); } });
  auto *split = GTK_PANED (gtk_paned_new (GTK_ORIENTATION_VERTICAL));
  gtk_widget_set_name (GTK_WIDGET (split), "masks-split");
  gtk_paned_set_wide_handle (split, true);
  gtk_widget_set_vexpand (GTK_WIDGET (split), true);
  gtk_box_append (box, GTK_WIDGET (split));
  const auto part = [settings = preferences] (GtkBox *&content)
    {
      auto *scroll = GTK_SCROLLED_WINDOW (gtk_scrolled_window_new ());
      gtk_scrolled_window_set_policy (scroll, GTK_POLICY_NEVER,
                                      GTK_POLICY_AUTOMATIC);
      gtk_scrolled_window_set_min_content_height (scroll, 80);
      gtk_widget_add_css_class (GTK_WIDGET (scroll), "sidebar");
      content = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
      gtk_scrolled_window_set_child (scroll, GTK_WIDGET (content));
      bind_sidebar_scroll (
          scroll,
          [settings]
            {
              return settings ? settings->get (sidebar_scroll_default)
                              : sidebar_scroll_default.initial;
            });
      return GTK_WIDGET (scroll);
    };
  gtk_paned_set_start_child (split, part (column));
  gtk_paned_set_end_child (split, part (lower));
  gtk_paned_set_shrink_start_child (split, false);
  gtk_paned_set_shrink_end_child (split, false);
  if (preferences)
    {
      if (const auto position = preferences->get (masks::divider))
        {
          gtk_paned_set_position (split, position);
          gtk_paned_set_resize_start_child (split, false);
        }
      links.push_back (gtk::connect (
          split, "notify::position",
          [this, split]
            {
              if (gtk_widget_get_mapped (GTK_WIDGET (split))
                  && gtk_paned_get_position (split) > 0
                  && gtk_widget_get_height (GTK_WIDGET (split)) > 1)
                preferences->set (masks::divider,
                                  gtk_paned_get_position (split));
            }));
    }
  const auto leave = [this] { canvas_hint (canvas, ""); };
  const auto hint = [this] (bool folded)
    {
      const auto *op = item ();
      std::string name
          = op ? _ (operation (op->params.name).label) : _ ("blend mask");
      if (op && !op->name.empty ())
        name += " (" + op->name + ")";
      g_autofree char *message = g_markup_printf_escaped (
          !folded ? _ ("%s: blend mask panel - click to hide")
          : op && mask_active (*op)
              ? _ ("%s: blend mask - active, click to show the panel here")
              : _ ("%s: blend mask - off, click to show the panel here"),
          name.c_str ());
      canvas_hint (canvas, message);
    };
  gtk_widget_set_cursor_from_name (handle, "col-resize");
  links.push_back (gtk::connect (handle, "unmap", leave));
  bind_input (handle,
              { .drag =
                    [this, initial = 0, start = 0., moved = false] (
                        drag_phase phase, pointer_sample p) mutable
                  {
                    const graphene_point_t point{ float (p.x), float (p.y) };
                    graphene_point_t mapped;
                    if (!gtk_widget_compute_point (handle, GTK_WIDGET (stage),
                                                   &point, &mapped))
                      return;
                    if (phase == drag_phase::begin)
                      {
                        initial = width;
                        start = mapped.x;
                        moved = false;
                        return;
                      }
                    const auto delta = std::lround (mapped.x - start);
                    moved |= std::abs (delta) > 2;
                    if (phase == drag_phase::cancel)
                      width = initial;
                    else if (moved)
                      {
                        width = initial + (right ? -delta : delta);
                        width = std::clamp (width, masks::dock_width.minimum,
                                            masks::dock_width.maximum);
                      }
                    gtk_widget_set_size_request (dock.get (), width, -1);
                    if (phase == drag_phase::end)
                      {
                        if (!moved)
                          fold (true);
                        else if (preferences)
                          preferences->set (masks::dock_width, width);
                      }
                  },
                .motion = [hint] (pointer_sample) { hint (false); },
                .leave = leave,
                .capture = true });
  for (bool side : { false, true })
    {
      auto *pin = gtk_button_new_from_icon_name (side ? "go-previous-symbolic"
                                                      : "go-next-symbolic");
      pins[side] = pin;
      gtk_widget_set_name (pin, side ? "mask-pin-right" : "mask-pin-left");
      gtk_widget_set_tooltip_text (pin, _ ("show the blend mask panel"));
      gtk_widget_add_css_class (pin, "flat");
      gtk_widget_set_halign (pin, side ? GTK_ALIGN_END : GTK_ALIGN_START);
      gtk_widget_set_valign (pin, GTK_ALIGN_CENTER);
      gtk_overlay_add_overlay (surface, pin);
      links.push_back (gtk::connect (pin, "clicked",
                                     [this, side]
                                       {
                                         right = side;
                                         if (preferences)
                                           preferences->set (masks::side,
                                                             right);
                                         fold (false);
                                       }));
      links.push_back (gtk::connect (pin, "unmap", leave));
      bind_input (pin, { .motion = [hint] (pointer_sample) { hint (true); },
                         .leave = leave,
                         .secondary
                         = [this, pin] (pointer_sample) { options (pin); } });
    }
}

void
mask_editor::remove_dock ()
{
  place_later = {};
  if (!dock)
    return;
  for (auto *pin : pins)
    {
      unbind_input (pin);
      gtk_overlay_remove_overlay (surface, pin);
    }
  for (auto *content : { column, lower })
    bind_sidebar_scroll (GTK_SCROLLED_WINDOW (gtk_widget_get_ancestor (
                             GTK_WIDGET (content), GTK_TYPE_SCROLLED_WINDOW)),
                         sidebar_scroll_default.initial);
  unbind_input (handle);
  unbind_input (title);
  const auto parent = gtk_widget_get_parent (dock.get ());
  if (parent == GTK_WIDGET (stage))
    gtk_box_remove (stage, dock.get ());
  else if (parent)
    gtk_overlay_remove_overlay (surface, dock.get ());
  dock.reset ();
}

void
mask_editor::configure_dock ()
{
  const bool separate = position == masks::placement::canvas;
  const bool open = separate && expanded && (!always || visible_sides[right])
                    && (always
                        || (target && headers.at (*target).body
                            && gtk_widget_get_mapped (GTK_WIDGET (
                                headers.at (*target).body.get ()))));
  for (auto *pin : pins)
    gtk_widget_set_visible (pin, separate && !open
                                     && (target.has_value () || always));
  auto *widget = dock.get ();
  const auto current = gtk_widget_get_parent (widget);
  const auto wanted = always ? GTK_WIDGET (stage) : GTK_WIDGET (surface);
  if (current != wanted)
    {
      if (current == GTK_WIDGET (stage))
        gtk_box_remove (stage, widget);
      else if (current)
        gtk_overlay_remove_overlay (surface, widget);
      if (always)
        gtk_box_append (stage, widget);
      else
        gtk_overlay_add_overlay (surface, widget);
    }
  if (always)
    gtk_box_reorder_child_after (stage, widget,
                                 right ? GTK_WIDGET (surface) : nullptr);
  gtk_widget_set_halign (widget, always  ? GTK_ALIGN_FILL
                                 : right ? GTK_ALIGN_END
                                         : GTK_ALIGN_START);
  gtk_widget_set_size_request (widget, width, -1);
  gtk_button_set_icon_name (GTK_BUTTON (handle), right
                                                     ? "go-next-symbolic"
                                                     : "go-previous-symbolic");
  if ((gtk_widget_get_first_child (widget) == handle) != right)
    gtk_box_reorder_child_after (GTK_BOX (widget), handle,
                                 right ? nullptr
                                       : gtk_widget_get_last_child (widget));
  gtk_widget_set_opacity (handle, show_handle || always ? 1 : 0);
  gtk_widget_set_visible (widget, open);
  canvas_obstruction (canvas, open && !always ? widget : nullptr);
}

void
mask_editor::relocate ()
{
  if (dock)
    configure_dock ();
  const bool separate = page && gtk_widget_get_mapped (GTK_WIDGET (page))
                        && position != masks::placement::canvas;
  auto *to = separate                               ? page
             : position == masks::placement::canvas ? column
             : position == masks::placement::embedded && target && expanded
                 ? headers.at (*target).body.get ()
                 : nullptr;
  auto *widget = GTK_WIDGET (root.get ());
  auto *old = gtk_widget_get_parent (widget);
  if (old != GTK_WIDGET (to))
    {
      if (old)
        gtk_box_remove (GTK_BOX (old), widget);
      if (to)
        gtk_box_append (to, widget);
    }
  for (const auto &[id, h] : headers)
    if (h.body)
      gtk_button_set_icon_name (GTK_BUTTON (h.expand),
                                target == id && (expanded || separate)
                                    ? "pan-down-symbolic"
                                    : "pan-start-symbolic");
  if (to)
    update ();
}
}
