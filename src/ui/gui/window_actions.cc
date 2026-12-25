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
action_spec
_side (const char *name, const char *label, panel_side side, guint key,
       int position)
{
  return { name,
           label,
           [side] (const action_call &c)
             { c.host.show_side (side, !c.host.side_visible (side)); },
           {},
           { { key, GdkModifierType (GDK_CONTROL_MASK | GDK_SHIFT_MASK) } },
           action_place::menu,
           position,
           {},
           [side] (desk &d) { return d.side_visible (side); } };
}

void
_choose_panels (const action_call &c)
{
  std::vector<menu_action> entries;
  for (const auto &p : c.host.panels ().entries ())
    if (p.spec->heading)
      entries.push_back (
          { (p.shown ? "✓ " : "    ") + std::string (_ (p.spec->label)),
            [&d = c.host, name = p.spec->name, shown = p.shown]
              {
                if (shown)
                  d.panels ().show (name, false);
                else
                  d.panels ().reveal (name);
              } });
  entries.push_back ({ _ ("reset the arrangement"),
                       [&d = c.host] { d.panels ().reset (); } });
  const GdkRectangle top{
    gtk_widget_get_width (GTK_WIDGET (c.host.window ())) - 60, 30, 1, 1
  };
  popup_menu (GTK_WIDGET (c.host.window ()), std::move (entries), &top);
}

// the manual page of the panel with the focus, or of the view
void
_help (const action_call &c)
{
  const char *page = nullptr;
  for (const auto *p : c.host.opened ().parts)
    for (const auto &view : p->views)
      if (c.host.view () == view.name)
        page = view.help;
  auto *focus = gtk_window_get_focus (c.host.window ());
  for (const auto &p : c.host.panels ().entries ())
    if (auto *panel = c.host.panels ().widget (p.spec->name);
        focus && panel && p.spec->help
        && (focus == panel || gtk_widget_is_ancestor (focus, panel)))
      page = p.spec->help;
  c.host.help (page);
}

void
_about (const action_call &c)
{
  gtk_show_about_dialog (c.host.window (), "program-name", "darktable",
                         "version", DT_VERSION, "website",
                         "https://www.darktable.org/", "license-type",
                         GTK_LICENSE_GPL_3_0, nullptr);
}
}

namespace parts
{
extern const part window{
  .actions
  = { { "panels",
        N_ ("panels"),
        _choose_panels,
        {},
        {},
        action_place::menu,
        10 },
      _side ("panels/left", N_ ("left panels"), panel_side::left, GDK_KEY_l,
             11),
      _side ("panels/right", N_ ("right panels"), panel_side::right, GDK_KEY_r,
             12),
      _side ("panels/bottom", N_ ("bottom panels"), panel_side::bottom,
             GDK_KEY_b, 13),
      { "panels/hide",
        N_ ("hide panels and bars"),
        [] (const action_call &c)
          { c.host.hide_all (!c.host.alone_shown ()); },
        {},
        { { GDK_KEY_Tab } },
        action_place::menu,
        14,
        {},
        [] (desk &d) { return d.alone_shown (); } },
      { "fullscreen",
        N_ ("fullscreen"),
        [] (const action_call &c)
          {
            auto *window = c.host.window ();
            (gtk_window_is_fullscreen (window)
                 ? gtk_window_unfullscreen
                 : gtk_window_fullscreen) (window);
          },
        {},
        { { GDK_KEY_F11 } },
        action_place::menu,
        20,
        {},
        [] (desk &d)
          { return bool (gtk_window_is_fullscreen (d.window ())); } } }
};

extern const part help{
  .actions = { { "messages",
                 N_ ("messages"),
                 [] (const action_call &c)
                   { show_messages (c.host.window (), c.host.messages ()); },
                 {},
                 {},
                 action_place::menu,
                 80 },
               { "help",
                 N_ ("help"),
                 _help,
                 {},
                 { { GDK_KEY_F1 } },
                 action_place::menu,
                 95 },
               { "about",
                 N_ ("about darktable"),
                 _about,
                 {},
                 {},
                 action_place::menu,
                 96 } }
};
}
}
