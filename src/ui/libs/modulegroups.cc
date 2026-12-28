/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/libs/modulegroups.hpp"
#include "ui/dtgtk/paint.hpp"
#include "ui/libs/modulegroups_menu.hpp"

#include <algorithm>
#include <glib/gi18n.h>

namespace dt
{
module_groups::module_groups (GtkBox *parent, module_layouts &layouts,
                              std::function<void (GtkWidget *)> menu,
                              std::function<void ()> filter,
                              std::function<void ()> blur_hidden,
                              std::function<void ()> activate,
                              std::function<bool ()> allow_quick)
    : layouts (layouts),
      tabs (GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0))),
      entry (gtk_search_entry_new ()),
      presets (
          icon_button (_ ("presets\nctrl+click to manage"), paint_presets)),
      filter (std::move (filter)), allow_quick (std::move (allow_quick))
{
  auto *bar = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0));
  gtk_widget_set_hexpand (GTK_WIDGET (tabs), true);
  gtk_box_set_homogeneous (tabs, true);
  gtk_box_append (bar, GTK_WIDGET (tabs));
  gtk_widget_add_css_class (GTK_WIDGET (bar), "module-groups");
  gtk_widget_add_css_class (entry, "module-search");
  gtk_box_append (bar, presets);
  gtk_box_append (parent, GTK_WIDGET (bar));
  gtk_box_append (parent, entry);
  gtk_widget_set_hexpand (entry, true);
  gtk_editable_set_width_chars (GTK_EDITABLE (entry), 0);
  gtk_search_entry_set_placeholder_text (GTK_SEARCH_ENTRY (entry),
                                         _ ("search modules by name or tag"));
  links.push_back (gtk::connect (entry, "changed",
                                 [this, blur = std::move (blur_hidden)]
                                   {
                                     const auto *text = gtk_editable_get_text (
                                         GTK_EDITABLE (entry));
                                     if (query == text)
                                       return;
                                     query = text;
                                     forced.clear ();
                                     const bool cleared = query.empty ();
                                     sync ();
                                     this->filter ();
                                     if (cleared)
                                       blur ();
                                   }));
  links.push_back (gtk::connect (entry, "activate", std::move (activate)));
  links.push_back (gtk::connect (
      entry, "stop-search",
      [this]
        {
          gtk_editable_set_text (GTK_EDITABLE (entry), "");
          gtk_root_set_focus (gtk_widget_get_root (entry), nullptr);
        }));
  links.push_back (gtk::connect (presets, "clicked",
                                 [this, menu = std::move (menu)]
                                   { menu (presets); }));
  bind_input (
      presets,
      { .capture = true,
        .event = [this] (GdkEvent *event)
          {
            if (gdk_event_get_event_type (event) != GDK_BUTTON_PRESS
                || !(gdk_event_get_modifier_state (event) & GDK_CONTROL_MASK))
              return false;
            manage ();
            return true;
          } });
  rebuild ();
}

module_groups::~module_groups ()
{
  unbind_input (presets);
  cancel_dialog (presets);
  for (auto &[tab, button] : buttons)
    {
      unbind_input (GTK_WIDGET (button));
      cancel_dialog (GTK_WIDGET (button));
    }
}

void
module_groups::show (module_tab tab)
{
  if (tab == module_tab (module_view::quick) && !quick () && !allow_quick ())
    tab = module_view::all;
  forced.clear ();
  layouts.show (tab);
  query.clear ();
  sync ();
  filter ();
}

void
module_groups::sync ()
{
  if (query != gtk_editable_get_text (GTK_EDITABLE (entry)))
    gtk_editable_set_text (GTK_EDITABLE (entry), query.c_str ());
  const auto current = layouts.tab ();
  for (auto &[tab, button] : buttons)
    gtk_toggle_button_set_active (button, query.empty () && forced.empty ()
                                              && tab == current);
}

void
module_groups::rebuild ()
{
  group_links.clear ();
  for (auto &[tab, button] : buttons)
    {
      unbind_input (GTK_WIDGET (button));
      cancel_dialog (GTK_WIDGET (button));
      gtk_box_remove (tabs, GTK_WIDGET (button));
    }
  buttons.clear ();
  const auto &layout = layouts.active ();
  const auto add
      = [this] (module_tab tab, const char *tip, const std::string &icon)
    {
      auto *button = toggle_button (tip, module_group_icon (icon));
      buttons.emplace (tab, GTK_TOGGLE_BUTTON (button));
      gtk_box_append (tabs, button);
      group_links.push_back (gtk::connect (
          button, "clicked",
          [this, tab]
            {
              show (query.empty () && tab != module_tab (module_view::quick)
                            && tab == layouts.tab ()
                        ? module_view::all
                        : tab);
            }));
      bind_input (
          button,
          { .secondary = [this, tab, button] (pointer_sample)
              {
                if (tab != module_tab (module_view::active))
                  return module_group_menu (button, layouts, tab,
                                            [this] { show (layouts.tab ()); });
                const auto active = [this] (bool history)
                  {
                    auto next = layouts.active ();
                    next.history = history;
                    layouts.modify (std::move (next));
                    show (module_view::active);
                  };
                const bool all
                    = layouts.tab () == module_tab (module_view::all);
                const bool history = layouts.active ().history;
                popup_menu (button,
                            { { _ ("show all modules"),
                                [this] { show (module_view::all); }, all },
                              { _ ("show active and history modules"),
                                [active] { active (true); }, !all && history },
                              { _ ("show active modules only"), [active]
                                  { active (false); }, !all && !history } });
              } });
    };
  const bool single = layout.search && layout.groups.empty ();
  if (!single)
    {
      if (layout.quick)
        add (module_view::quick, _ ("quick access panel"), "quick");
      add (module_view::active, _ ("show only active modules"), "active");
      for (std::size_t i = 0; i < layout.groups.size (); ++i)
        add (i, layout.groups[i].name.c_str (), layout.groups[i].icon);
    }
  gtk_widget_set_visible (GTK_WIDGET (tabs), !single);
  gtk_widget_set_visible (entry, layout.search);
  auto *bar = GTK_BOX (gtk_widget_get_parent (presets));
  auto *parent
      = single ? bar : GTK_BOX (gtk_widget_get_parent (GTK_WIDGET (bar)));
  if (gtk_widget_get_parent (entry) != GTK_WIDGET (parent))
    {
      auto keep = gtk::hold (entry);
      gtk_box_remove (GTK_BOX (gtk_widget_get_parent (entry)), entry);
      gtk_box_insert_child_after (parent, entry,
                                  single ? nullptr : GTK_WIDGET (bar));
    }
  sync ();
}

void
module_groups::manage ()
{
  layouts.manage (presets,
                  [this]
                    {
                      rebuild ();
                      show (layouts.tab ());
                    });
}

void
module_groups::search ()
{
  gtk_widget_set_visible (entry, true);
  gtk_widget_grab_focus (entry);
}

bool
module_groups::quick () const
{
  return forced.empty () && query.empty ()
         && layouts.tab () == module_tab (module_view::quick);
}

bool
module_groups::visible (std::string_view name, bool enabled, bool in_history,
                        const std::string &label) const
{
  if (!forced.empty ())
    return forced == name;
  return layouts.active ().visible (layouts.tab (), name, enabled, in_history,
                                    query, label);
}

void
module_groups::reveal (std::string_view operation)
{
  const auto &groups = layouts.active ().groups;
  for (std::size_t i = 0; i < groups.size (); ++i)
    if (groups[i].modules.contains (operation))
      return show (i);
  query.clear ();
  forced = operation;
  sync ();
  filter ();
}
}
