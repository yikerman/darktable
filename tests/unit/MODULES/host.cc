/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/demosaic/settings.h"
#include "session/prepare_import.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/RECIPES/menu.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/presets.hpp"
#include "ui/gui/shortcuts.hpp"

#include <format>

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
_drag_crop (desktop &d)
{
  auto &room = *d.editor ();
  auto *canvas = room.canvas ();
  auto &panels = *room.panels ();
  auto &editor = room.current ()->document.editor;
  const auto initial = editor.current ();
  const auto steps = editor.revisions ().size ();
  check (panels.toggle ("crop", {}));
  const auto id = panels.focused ().value ();
  wait ([&] { return canvas_mapping (canvas).has_value (); });
  gtk_test_widget_wait_for_draw (canvas);
  const auto at = [&] (double x)
    {
      const auto p = canvas_mapping (canvas)->forward ({ x, 1 });
      const graphene_point_t from{ float (p.x), float (p.y) };
      graphene_point_t to;
      check (gtk_widget_compute_point (canvas, GTK_WIDGET (d.window ()), &from,
                                       &to));
      const int scale = gtk_widget_get_scale_factor (canvas);
      return std::format ("mousemove --window %1 {} {} ", int (to.x * scale),
                          int (to.y * scale));
    };
  for (bool cancel : { true, false })
    {
      send (at (0) + "mousedown 1");
      wait ([&] { return editor.dragging ().has_value (); });
      send (at (2));
      wait ([&] { return editor.current () != initial; });
      if (cancel)
        {
          send ("key Escape");
          wait ([&] { return editor.current () == initial; });
          check (editor.revisions ().size () == steps
                 && panels.focused () == id && !editor.control (id)->enabled);
        }
      send ("mouseup 1");
      wait ([&] { return !editor.dragging (); });
    }
  check (editor.revisions ().size () == 2 && editor.control (id)->enabled);
  render_options options;
  adjust_view (canvas, options);
  check (options.unframed.contains (id));
  panels.show (panel_page::quick);
  check (!panels.groups ().quick () && panels.focused () == id
         && posted (d, "close 'crop' before switching to quick access panel"));
  check (room.add_operation ("ashift"));
  check (panels.focused () == id);
  options = {};
  adjust_view (canvas, options);
  check (options.unframed.contains (id));
  check (d.run ("undo"));
  check (d.run ("undo") && editor.current () == initial);
  const auto before_focus = editor.revisions ().size ();
  check (panels.toggle ("vignette", {}));
  const auto vignette = panels.focused ().value ();
  check (!editor.control (vignette)->enabled);
  const auto center = canvas_mapping (canvas)->forward (
      { .5 * chart_region.width, .5 * chart_region.height });
  const graphene_point_t from{ float (center.x), float (center.y) };
  graphene_point_t to;
  check (
      gtk_widget_compute_point (canvas, GTK_WIDGET (d.window ()), &from, &to));
  const int scale = gtk_widget_get_scale_factor (canvas);
  const auto hover_center = [&]
    {
      gtk_test_widget_wait_for_draw (canvas);
      send (std::format ("mousemove --window %1 {} {} sleep 0.05 "
                         "mousemove --window %1 {} {}",
                         int (to.x * scale) + 20, int (to.y * scale) + 20,
                         int (to.x * scale), int (to.y * scale)));
      wait (
          [&]
            {
              auto *cursor = gtk_widget_get_cursor (canvas);
              return cursor
                     && g_strcmp0 (gdk_cursor_get_name (cursor), "move") == 0;
            });
    };
  hover_center ();
  check (panels.toggle ("exposure", {}));
  check (!gtk_widget_get_cursor (canvas)
         && !canvas_key (canvas, GDK_KEY_Escape, {}));
  check (panels.focus (vignette));
  hover_center ();
  check (panels.toggle ("vignette", {}));
  check (!gtk_widget_get_cursor (canvas)
         && !canvas_key (canvas, GDK_KEY_Escape, {}));
  check (editor.current () == initial
         && editor.revisions ().size () == before_focus
         && !editor.control (vignette)->enabled && !editor.dragging ());
}

static void
_edit (desktop &d)
{
  auto &room = *d.editor ();
  auto &panels = *room.panels ();
  auto &editor = room.current ()->document.editor;
  auto *page = room.page (panel_page::modules);
  auto *bar = d.panels ().widget ("modulegroups");
  check (bar && gtk_widget_get_mapped (bar)
         && !gtk_widget_get_ancestor (bar, GTK_TYPE_SCROLLED_WINDOW));
  auto *entry = GTK_EDITABLE (
      find (bar, [] (GtkWidget *w) { return GTK_IS_SEARCH_ENTRY (w); }));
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
  panels.show (panel_page::quick);
  check (panels.groups ().quick () && !panels.focused ());
  send ("key c");
  wait ([&] { return !panels.expanded (crop); });
  check (!panels.groups ().quick ());
  check (editor.untouched ());
  shortcuts::store (
      d, { { { inputs::kind::key, GDK_KEY_F8 },
             { "threshold", "hotpixels", shortcut_effect::edit } } });
  send ("key F8");
  wait ([&] { return _label (page, "hot pixel correction"); });
  check (editor.untouched () && !popup ());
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
  check (panels.toggle ("colorize", {}));
  check (!*gtk_editable_get_text (entry) && _label (page, "colorize")
         && !_label (page, "astrophoto denoise")
         && !_label (page, "color calibration"));
  check (panels.toggle ("colorize", {}));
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
  panels.show (panel_page::quick);
  for (const auto &control : layout.controls)
    if (control.label () && panels.available (control.operation))
      {
        auto *w = find (page,
                        [&] (GtkWidget *w)
                          {
                            const auto *a = gtk::attached<field_address> (w);
                            return a && a->key == control.key
                                   && editor.control (a->id)
                                   && editor.control (a->id)->params.name
                                          == control.operation
                                   && gtk_widget_get_ancestor (w, GTK_TYPE_BOX)
                                   && gtk_widget_get_mapped (w);
                          });
        if (!w)
          g_error ("missing quick control %s/%s", control.operation.c_str (),
                   control.key.c_str ());
      }
  check (editor.current () == original);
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
  _drag_crop (d);
  panels.show (panel_page::quick);
  const auto saved = layouts.capture ();
  d.change_settings (
      [] (settings_store &s)
        { s.set (workflow_choice, int (pixel_workflow::agx)); });
  check (layouts.capture () == saved && room.panels ()->groups ().quick ());
  const auto &scene = layouts.entries ().at ("workflow: scene-referred");
  check (scene.groups.front ().modules.contains ("agx")
         && !scene.groups.front ().modules.contains ("sigmoid"));
  d.settings ().save ();
}

static void
_sensor (desktop &d)
{
  auto &room = *d.editor ();
  auto &panels = *room.panels ();
  const auto image = room.current ();
  const auto &editor = image->document.editor;
  const auto initial = editor.current ();
  const auto &mosaic = step<ops::demosaic_settings> (*initial);
  const auto check_correction = [&] (bool available)
    {
      check (panels.available ("cacorrect") == available);
      check (panels.available ("colorreconstruct") == available);
      check (panels.toggle ("cacorrect", {}));
      auto *page = room.page (panel_page::modules);
      auto *text
          = _label (page, "only for Bayer raw files with 3 color channels");
      check (bool (text) != available);
      if (!available)
        {
          check (!room.add_operation ("cacorrect"));
          check (panels.toggle ("colorreconstruct", {}));
          check (_label (page, "not applicable"));
        }
    };
  check_correction (true);
  check (editor.current () == initial);
  auto mono = mosaic.params.as<ops::demosaic_settings> ();
  mono.method = ops::reconstruction::monochrome;
  check (
      image->actions.send (editor.id (), replace_settings{ mosaic.id, mono })
      == action_result::changed);
  const auto modified = editor.current ();
  check_correction (false);
  check (editor.current () == modified);
  check (d.run ("undo") && editor.current () == initial);
  check_correction (true);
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
          const auto raw = paths.output / "bayer.dng";
          write_bayer (raw);
          const auto id = import_photos (d.store (), d.events (),
                                         std::array{ prepare_import (raw) })
                              .front ();
          wait ([&] { return !d.busy () && d.browse ().size () == 2; });
          check (d.open (id));
          wait (
              [&]
                {
                  return !d.busy () && d.editor ()->current ()
                         && d.editor ()->current ()->document.version ().id
                                == id;
                });
          _sensor (d);
        }
      else
        _edit (d);
      d.close ();
      wait ([&] { return !d.window (); });
    }
}
