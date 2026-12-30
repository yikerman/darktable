/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/desktop/input.h"
#include "ui/gui/shortcuts.hpp"
#include "ui/gui/view_router.hpp"

#include <algorithm>
#include <format>
#include <glib/gi18n.h>

namespace dt::shortcuts
{
std::string
label (control input)
{
  std::string text;
  const auto key = input.type == kind::key ? input.code : 0;
  if (key || input.modifiers)
    {
      g_autofree char *keys
          = gtk_accelerator_get_label (key, GdkModifierType (input.modifiers));
      text = keys;
      if (key)
        return text;
    }
  switch (input.type)
    {
    case kind::key:
      return text;
    case kind::button:
      return text + _ ("mouse button") + " " + std::to_string (input.code);
    case kind::scroll:
      return text + (input.code ? _ ("horizontal scroll") : _ ("scroll"));
    case kind::knob:
      return text + std::format ("MIDI{} CC{}", input.device, input.code);
    case kind::note:
      return text
             + std::format ("MIDI{} {} {}", input.device, _ ("note"),
                            input.code);
    case kind::pad:
    case kind::axis:
      return text
             + std::format ("{}{} {} {}", _ ("gamepad"), input.device,
                            input.type == kind::axis ? _ ("axis")
                                                     : _ ("button"),
                            input.code);
    }
  g_assert_not_reached ();
}

const char *
tab_group (std::string_view key)
{
  return key.starts_with ("channel/") ? _ ("channel") : _ ("page");
}

std::string
name (const shortcut_target &target)
{
  if (target.operation.empty ())
    return target.name;
  const auto *op = find_operation (target.operation);
  std::string result = op ? _ (op->label) : target.operation;
  if (const auto *spec = parameter (target))
    result += std::string (" / ") + _ (spec->label);
  else if (const auto *element = panel_element::find (target))
    {
      if (element->type == panel_element::kind::graph)
        result += std::string (" / ") + _ ("graph");
      if (element->type == panel_element::kind::tab)
        result += std::string (" / ") + tab_group (target.name);
      result += std::string (" / ") + _ (element->label);
    }
  return result;
}

namespace
{
struct overlay
{
  gtk::weak<GtkPopover> popup;
};

void
_row (GtkGrid *grid, int index, const char *key, const char *action)
{
  int column = 0;
  for (const auto *text : { key, action })
    {
      auto *label = gtk_label_new (text);
      gtk_label_set_xalign (GTK_LABEL (label), 0);
      gtk_widget_set_hexpand (label, column);
      gtk_label_set_ellipsize (GTK_LABEL (label), PANGO_ELLIPSIZE_END);
      gtk_widget_set_tooltip_text (label, text);
      gtk_grid_attach (grid, label, column++, index, 1, 1);
    }
}
}

void
hide_help (desk &d)
{
  if (auto *window = d.window ())
    if (const auto saved = gtk::detach<overlay> (window))
      if (auto *menu = saved->popup.get ())
        {
          gtk_popover_popdown (menu);
          gtk_widget_unparent (GTK_WIDGET (menu));
        }
}

void
show_help (desk &d)
{
  hide_help (d);
  auto *window = GTK_WIDGET (d.window ());
  auto *menu = GTK_POPOVER (gtk_popover_new ());
  gtk::attach<overlay> (window, menu);
  gtk_popover_set_has_arrow (menu, false);
  gtk_popover_set_autohide (menu, false);
  gtk_widget_set_parent (GTK_WIDGET (menu), window);
  auto *scroll = gtk_scrolled_window_new ();
  gtk_widget_set_size_request (scroll, gtk_widget_get_width (window) - 30,
                               gtk_widget_get_height (window) - 30);
  gtk_popover_set_child (menu, scroll);
  const GdkRectangle top{ 0, 0, gtk_widget_get_width (window), 1 };
  gtk_popover_set_pointing_to (menu, &top);
  auto *columns = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_scrolled_window_set_child (GTK_SCROLLED_WINDOW (scroll), columns);
  auto add = [columns] (const char *title)
    {
      auto *grid = GTK_GRID (gtk_grid_new ());
      gtk_grid_set_row_spacing (grid, 5);
      gtk_grid_set_column_spacing (grid, 12);
      auto *heading = gtk_label_new (title);
      gtk_widget_add_css_class (heading, "heading");
      gtk_widget_set_margin_bottom (heading, 12);
      gtk_grid_attach (grid, heading, 0, 0, 2, 1);
      gtk_widget_set_hexpand (GTK_WIDGET (grid), true);
      gtk_widget_set_valign (GTK_WIDGET (grid), GTK_ALIGN_START);
      gtk_box_append (GTK_BOX (columns), GTK_WIDGET (grid));
      _row (grid, 1, _ ("shortcut"), _ ("action"));
      return grid;
    };
  auto *mouse = add (_ ("mouse actions"));
  if (d.view () == "lighttable")
    {
      _row (mouse, 2, _ ("left double-click"), _ ("open image in darkroom"));
      _row (mouse, 3, _ ("scroll"), _ ("scroll the collection"));
      _row (mouse, 4, _ ("ctrl+scroll"),
            _ ("change number of images per row"));
      _row (mouse, 5, _ ("left-click"), _ ("select an image"));
      _row (mouse, 6, _ ("shift+left-click"),
            _ ("select range from last image"));
      _row (mouse, 7, _ ("ctrl+left-click"),
            _ ("add image to or remove it from selection"));
    }
  else if (d.view () == "map")
    {
      _row (mouse, 2, _ ("left double-click"),
            _ ("[on image] open in darkroom"));
      _row (mouse, 3, _ ("left double-click"), _ ("[on map] zoom map"));
      _row (mouse, 4, _ ("drag and drop"), _ ("move image location"));
      _row (mouse, 5, _ ("drag inside location"),
            _ ("move selected ellipse or rectangle"));
      _row (mouse, 6, _ ("ctrl+drag"),
            _ ("move image inside location, release ctrl before drop"));
      _row (mouse, 7, _ ("scroll inside location"), _ ("resize location"));
      _row (mouse, 8, _ ("shift+scroll"), _ ("resize location width"));
      _row (mouse, 9, _ ("ctrl+scroll"), _ ("resize location height"));
    }
  else if (d.view () == "slideshow")
    {
      _row (mouse, 2, _ ("left-click"), _ ("go to next image"));
      if (!d.actions ().lookup ({ kind::button, GDK_BUTTON_SECONDARY },
                                d.view ()))
        _row (mouse, 3, _ ("right-click"), _ ("go to previous image"));
    }
  else if (d.editor ())
    {
      _row (mouse, 2, _ ("scroll"), _ ("zoom"));
      _row (mouse, 3, _ ("drag"), _ ("pan"));
      _row (mouse, 4, _ ("right-click"), _ ("edit slider value"));
      _row (mouse, 5, _ ("left double-click"), _ ("reset control"));
    }
  auto *global = add (_ ("global")), *local = add (_ ("views"));
  int g = 2, l = 2;
  auto entries = d.actions ().bindings ();
  std::ranges::sort (entries, {}, &shortcut::input);
  for (const auto &s : entries)
    if (d.actions ().lookup (s.input, d.view ()) == s)
      {
        const auto action = s.target.operation.empty ()
                                ? d.actions ().find (s.target.name)
                                : nullptr;
        const bool broad = action && action->views.empty ();
        const auto description = action
                                     ? std::string (_ (action->label.c_str ()))
                                     : name (s.target);
        _row (broad ? global : local, broad ? g++ : l++,
              label (s.input).c_str (), description.c_str ());
      }
  gtk_popover_popup (menu);
}
}
