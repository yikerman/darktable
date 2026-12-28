/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/prepare_import.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/RECIPES/menu.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"

using namespace dt;
using namespace dt::cases;

static GtkWidget *
_label (GtkWidget *root, std::string_view text)
{
  return find (root,
               [text] (GtkWidget *w)
                 {
                   return GTK_IS_LABEL (w) && gtk_widget_get_mapped (w)
                          && std::string_view (
                                 gtk_label_get_text (GTK_LABEL (w)))
                                 .contains (text);
                 });
}

static void
_edit (desktop &d)
{
  auto &room = *d.editor ();
  auto &panels = *room.panels ();
  auto &editor = room.current ()->document.editor;
  auto *page = room.page (panel_page::modules);
  auto *entry = GTK_EDITABLE (
      find (page, [] (GtkWidget *w) { return GTK_IS_SEARCH_ENTRY (w); }));
  check (entry);
  const auto original = editor.current ();
  check (original->stack.empty ());
  gtk_widget_grab_focus (room.canvas ());
  send ("windowfocus --sync key e");
  auto popup = [&]
    {
      return find (
          GTK_WIDGET (room.canvas_overlay ()), [] (GtkWidget *w)
            { return GTK_IS_SPIN_BUTTON (w) && gtk_widget_get_mapped (w); });
    };
  wait (popup);
  send ("key Escape");
  wait ([&] { return !popup (); });
  check (editor.untouched ());
  send ("key c");
  wait ([&] { return panels.focused ().has_value (); });
  auto crop = panels.focused ().value ();
  check (panels.expanded (crop) && editor.control (crop)->params.name == "crop"
         && !editor.control (crop)->enabled);
  send ("key c");
  wait ([&] { return !panels.expanded (crop); });
  check (editor.untouched ());
  auto search = [&] (const char *name)
    {
      gtk_editable_set_text (entry, name);
      g_signal_emit_by_name (entry, "activate");
    };
  search ("mirror");
  check (_label (page, "orientation"));
  search ("saturation");
  check (_label (page, "color contrast"));
  for (const auto &[name, reason] :
       { std::pair{ "hot pixels", "only works for raw images" },
         std::pair{ "raw denoise", "only works for raw images" },
         std::pair{ "raw black", "only works for the sensors" } })
    {
      search (name);
      check (_label (page, reason));
    }
  search ("non-local means");
  check (editor.untouched ());
  check (d.run ("search modules"));
  send ("key ctrl+a type 'scale pixels'");
  wait ([&] { return _label (page, "scale pixels"); });
  send ("key Return");
  wait (
      [&]
        {
          auto id = panels.focused ();
          return id && editor.control (*id)->params.name == "scalepixels";
        });
  const auto scale = panels.focused ().value ();
  check (editor.untouched ());
  gtk_spin_button_set_value (
      bauhaus::entry (panels.field (scale, "pixel_aspect_ratio")), 1.25);
  wait ([&] { return editor.revisions ().size () == 2; });
  check (editor.current ()->stack.size () == 1
         && editor.current ()->stack.front ().id == scale);
  check (room.add_operation ("scalepixels")
         && editor.revisions ().size () == 2);
  check (d.run ("undo"));
  check (editor.current () == original && !*gtk_editable_get_text (entry));
  search ("color correction");
  check (editor.control (panels.focused ().value ())->params.name
         == "colorcorrection");
  search ("colorize");
  const auto color = panels.focused ().value ();
  check (editor.control (color)->params.name == "colorize");
  auto hue = gtk::hold (panels.field (color, "hue"));
  gtk_spin_button_set_value (bauhaus::entry (hue.get ()), 123.25);
  wait ([&] { return editor.current () != original; });
  check (editor.revisions ().size () == 2
         && editor.current ()->stack.size () == 1);
  send ("key ctrl+z");
  wait ([&] { return editor.current () == original; });
  check (!*gtk_editable_get_text (entry));
  gtk_spin_button_set_value (bauhaus::entry (hue.get ()), 180);
  check (editor.current () == original);
  search ("local contrast");
  const auto local = panels.focused ().value ();
  check (editor.control (local)->params.name == "bilat");
  auto *menu = panels.menu (local);
  check (menu && activate_preset (menu, "clarity"));
  wait ([&] { return _label (page, "clarity"); });
  check (d.run ("undo") && editor.current () == original);
  check (!_label (page, "clarity"));

  auto &layouts = room.layouts ();
  auto layout = layouts.active ();
  layout.controls = { { "exposure", "ev" }, { "exposure", "black" } };
  layouts.modify (layout);
  panels.groups ().rebuild ();
  panels.show (panel_page::quick);
  const auto exposure = [&] (std::string_view key)
    {
      return find (page,
                   [key] (GtkWidget *w)
                     {
                       const auto *a = gtk::attached<field_address> (w);
                       return a && a->key == key && gtk_widget_get_mapped (w);
                     });
    };
  auto ev = gtk::hold (exposure ("ev"));
  check (ev && exposure ("black"));
  const auto id = gtk::attached<field_address> (ev.get ())->id;
  check (gtk_widget_grab_focus (bauhaus::track (ev.get ())));
  gtk_spin_button_set_value (bauhaus::entry (ev.get ()), 1.5);
  wait ([&] { return editor.current ()->stack.size () == 1; });
  check (editor.revisions ().size () == 2
         && editor.current ()->stack.front ().params.get ("ev") == 1.5f);
  check (panels.focus (id) && panels.field (id, "ev") == ev.get ());
  panels.show (panel_page::quick);
  check (ev.get () == exposure ("ev"));
  check (d.run ("undo") && editor.current () == original);
  check (exposure ("ev") && exposure ("ev") != ev.get ());
  gtk_spin_button_set_value (bauhaus::entry (ev.get ()), 4);
  check (editor.current () == original);
  d.settings ().save ();
}

int
main ()
{
  profile paths;
  g_set_prgname ("darktable");
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.modules", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  g_log_set_writer_func (popup_log, nullptr, nullptr);
  g_object_set (gtk_settings_get_default (), "gtk-enable-animations", false,
                nullptr);
  const auto file = paths.output / "modules.tif";
  write_chart (file);
  for (bool again : { false, true })
    {
      desktop d (app, paths.database);
      if (!again)
        import_photos (d.store (), d.events (),
                       std::array{ prepare_import (file) });
      wait ([&] { return !d.busy () && d.browse ().size () == 1; });
      check (d.open (d.browse ().page (0, 1).rows.front ().id));
      wait ([&] { return !d.busy () && d.editor ()->current (); });
      if (again)
        {
          auto &layouts = d.editor ()->layouts ();
          check (layouts.selected () == "last modified layout"
                 && layouts.tab () == module_tab (module_view::quick)
                 && layouts.active ().controls.size () == 2);
          check (_label (d.editor ()->page (panel_page::modules), "exposure"));
        }
      else
        _edit (d);
      d.close ();
      wait ([&] { return !d.window (); });
    }
}
