/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/view_router.hpp"
#include <glib/gi18n.h>

namespace dt
{
namespace
{
using enum selection_set;
struct choice
{
  selection_set which;
  const char *name, *label, *tip;
  accelerator key{};
};

constexpr std::array choices{
  choice{ all,
          "select/all",
          N_ ("select all"),
          N_ ("select all images in current collection"),
          { GDK_KEY_a, GDK_CONTROL_MASK } },
  choice{ none,
          "select/none",
          N_ ("select none"),
          N_ ("clear selection"),
          { GDK_KEY_a, GdkModifierType (GDK_CONTROL_MASK | GDK_SHIFT_MASK) } },
  choice{ invert,
          "select/invert",
          N_ ("invert selection"),
          N_ ("select unselected images\nin current collection"),
          { GDK_KEY_i, GDK_CONTROL_MASK } },
  choice{ film_roll, "select/film_roll", N_ ("select film roll"),
          N_ ("select all images which are in the same\nfilm roll as the "
              "selected images") },
  choice{ untouched, "select/untouched", N_ ("select untouched"),
          N_ ("select untouched images in\ncurrent collection") }
};

bool
_enabled (const browse_session &b, selection_set which)
{
  if (which == none || which == film_roll)
    return !b.selection ().empty ();
  return which == all ? b.selection ().size () < b.size () : b.size () > 0;
}

std::vector<action_spec>
_actions ()
{
  std::vector<action_spec> result;
  for (const auto &item : choices)
    {
      action_spec spec{ item.name,
                        item.label,
                        [which = item.which] (const action_call &call)
                          { call.host.browse ().select (which); },
                        { "lighttable" } };
      spec.enabled = [which = item.which] (const action_call &call)
        { return _enabled (call.host.browse (), which); };
      if (item.key.key)
        spec.keys.push_back (item.key);
      result.push_back (std::move (spec));
    }
  return result;
}

panel_instance
_selection (desk &d)
{
  auto *grid = GTK_GRID (gtk_grid_new ());
  gtk_widget_add_css_class (GTK_WIDGET (grid), "selection-actions");
  gtk_grid_set_column_homogeneous (grid, true);
  gtk_grid_set_column_spacing (grid, 2);
  gtk_grid_set_row_spacing (grid, 2);
  auto links = std::make_shared<gtk::connections> ();
  std::array<GtkWidget *, choices.size ()> buttons{};
  for (std::size_t i = 0; i < choices.size (); ++i)
    {
      const auto &item = choices[i];
      auto *button = gtk_button_new_with_label (_ (item.label));
      buttons[i] = button;
      gtk_label_set_ellipsize (
          GTK_LABEL (gtk_button_get_child (GTK_BUTTON (button))),
          PANGO_ELLIPSIZE_START);
      gtk_widget_set_tooltip_text (button, _ (item.tip));
      links->push_back (gtk::connect (button, "clicked", [&d, name = item.name]
                                        { d.run (name); }));
      gtk_grid_attach (grid, button, i % 2, i / 2,
                       item.which == untouched ? 2 : 1, 1);
    }
  return { GTK_WIDGET (grid), links, [&d, buttons]
             {
               for (std::size_t i = 0; i < choices.size (); ++i)
                 gtk_widget_set_sensitive (
                     buttons[i], _enabled (d.browse (), choices[i].which));
             } };
}
}

namespace parts
{
extern const part selection{
  .panels
  = { { .name = "select",
        .label = N_ ("selection"),
        .views = { "lighttable" },
        .side = panel_side::right,
        .position = 0,
        .build = _selection,
        .expanded = false,
        .help = "module-reference/utility-modules/lighttable/select/" } },
  .actions = _actions ()
};
}
}
