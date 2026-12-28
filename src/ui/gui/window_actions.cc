/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/desktop/theme.h"
#include "ui/gui/view_router.hpp"
#include "ui/views/darkroom.hpp"

#include <format>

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
           [side] (const action_call &c) { c.host.toggle_border (side); },
           {},
           { { key, GdkModifierType (GDK_CONTROL_MASK | GDK_SHIFT_MASK) } },
           action_place::menu,
           position,
           {},
           [side] (desk &d) { return d.side_visible (side); } };
}

action_spec
_bar (const char *name, const char *label, panel_side side, guint key = 0)
{
  action_spec spec{ name, label, [side] (const action_call &c)
                      {
                        c.host.show_side (side, !c.host.side_visible (side));
                      } };
  if (key)
    spec.keys.push_back ({ key, GDK_CONTROL_MASK });
  return spec;
}

action_spec
_pair (const char *name, const char *label, panel_side outer, panel_side inner)
{
  return { name, label, [outer, inner] (const action_call &c)
             {
               bool show = !c.host.side_visible (outer)
                           && !c.host.side_visible (inner);
               c.host.show_side (outer, show);
               c.host.show_side (inner, show);
             } };
}

void
_collapse (const action_call &c)
{
  auto &host = c.host;
  if (host.alone_shown ()
      || host.settings ().text ("ui", "collapse_help_shown") == "1")
    {
      host.hide_all (!host.alone_shown ());
      return;
    }
  confirm (GTK_WIDGET (host.window ()), _ ("collapsing panels"),
           _ ("this is the first time you pressed the shortcut\n"
              "to collapse all side and top/bottom panels.\n"
              "by default this is the TAB key.\n"
              "pressing it again will restore the panels.\n\n"
              "do you want to collapse all panels now?"),
           [&host]
             {
               host.settings ().set_text ("ui", "collapse_help_shown", "1");
               host.hide_all (true);
             });
}

panel_instance
_brand (desk &d)
{
  auto *button = gtk_button_new ();
  auto *row = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 5));
  auto *logo = gtk_picture_new_for_resource (seasonal_logo_resource ());
  gtk_widget_set_size_request (logo, 60, 50);
  gtk_widget_set_margin_top (logo, 7);
  gtk_picture_set_content_fit (GTK_PICTURE (logo), GTK_CONTENT_FIT_SCALE_DOWN);
  gtk_box_append (row, logo);
  auto *stack = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  auto *wordmark
      = gtk_picture_new_for_resource ("/org/darktable/themes/dt_text.svg");
  gtk_widget_set_size_request (wordmark, 103, 19);
  gtk_picture_set_content_fit (GTK_PICTURE (wordmark),
                               GTK_CONTENT_FIT_SCALE_DOWN);
  gtk_widget_set_halign (wordmark, GTK_ALIGN_START);
  gtk_widget_set_margin_top (GTK_WIDGET (stack), 12);
  gtk_box_append (stack, wordmark);
  auto *version = gtk_label_new (DT_VERSION);
  gtk_label_set_xalign (GTK_LABEL (version), 0);
  gtk_box_append (stack, version);
  gtk_box_append (row, GTK_WIDGET (stack));
  gtk_button_set_child (GTK_BUTTON (button), GTK_WIDGET (row));
  gtk_widget_add_css_class (button, "brand");
  gtk_widget_set_focus_on_click (button, false);
  gtk_widget_set_tooltip_text (button, _ ("about darktable"));
  return { button, std::make_shared<gtk::connection> (gtk::connect (
                       button, "clicked", [&d] { d.run ("about"); })) };
}

panel_instance
_hinter (desk &d)
{
  auto *label = gtk_label_new ("");
  gtk_label_set_ellipsize (GTK_LABEL (label), PANGO_ELLIPSIZE_END);
  gtk_label_set_justify (GTK_LABEL (label), GTK_JUSTIFY_CENTER);
  gtk_widget_set_hexpand (label, true);
  gtk_widget_set_vexpand (label, true);
  return { label,
           {},
           [&d, label]
             {
               std::string fallback;
               if (!d.side_visible (panel_side::top_toolbar))
                 {
                   const auto &browse = d.browse ();
                   const auto count = std::format (
                       "{} / {}", browse.selection ().size (), browse.size ());
                   g_autofree char *text = g_strdup_printf (
                       _ ("%s in current collection"), count.c_str ());
                   fallback = text;
                 }
               auto *canvas = d.editor () ? d.editor ()->canvas () : nullptr;
               if (canvas)
                 bind_canvas_hints (canvas, GTK_LABEL (label),
                                    std::move (fallback));
               else
                 gtk_label_set_text (GTK_LABEL (label), fallback.c_str ());
             } };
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
  .panels = { { .name = "darktable",
                .label = N_ ("darktable"),
                .views = {},
                .side = panel_side::header,
                .position = 0,
                .build = _brand,
                .heading = false,
                .slot = panel_slot::start },
              { .name = "hinter",
                .label = N_ ("hinter"),
                .views = { "lighttable", "darkroom", "map", "tethering" },
                .side = panel_side::header,
                .position = 1,
                .build = _hinter,
                .heading = false } },
  .actions
  = { { "quit",
        N_ ("quit"),
        [] (const action_call &c) { c.host.close (); },
        {},
        { { GDK_KEY_q, GDK_CONTROL_MASK } } },
      { "panels",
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
      _side ("panels/top", N_ ("top"), panel_side::header, GDK_KEY_t, 13),
      _bar ("panels/header", N_ ("header"), panel_side::header, GDK_KEY_h),
      _bar ("panels/filmstrip", N_ ("filmstrip and timeline"),
            panel_side::bottom, GDK_KEY_f),
      _bar ("panels/top_toolbar", N_ ("top toolbar"), panel_side::top_toolbar),
      _bar ("panels/bottom_toolbar", N_ ("bottom toolbar"),
            panel_side::bottom_toolbar),
      _pair ("panels/all_top", N_ ("all top"), panel_side::header,
             panel_side::top_toolbar),
      _pair ("panels/all_bottom", N_ ("all bottom"), panel_side::bottom,
             panel_side::bottom_toolbar),
      { "panels/controls",
        N_ ("collapsing controls"),
        [] (const action_call &c) { c.host.toggle_controls (); },
        {},
        { { GDK_KEY_b } } },
      { "panels/hide",
        N_ ("hide panels and bars"),
        _collapse,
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
          { return bool (gtk_window_is_fullscreen (d.window ())); } } },
  .settings = { workspace_preferences () }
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
                 {},
                 action_place::toolbar_end,
                 95,
                 {},
                 {},
                 [] (const paint_context &ctx)
                   {
                     auto *cr = ctx.cr;
                     cairo_arc (cr, .5, .25, .2, -G_PI, G_PI / 4);
                     cairo_arc_negative (cr, .85, .7, .35, -.75 * G_PI, -G_PI);
                     cairo_stroke (cr);
                     cairo_arc (cr, .5, .925, .04, 0, 2 * G_PI);
                     cairo_fill (cr);
                   } },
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
