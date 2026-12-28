/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/prepare_import.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/masks/options.hpp"

#include <cmath>
#include <format>

using namespace dt;
using namespace dt::cases;

static void
move (desktop &d, GtkWidget *w, double x, double y)
{
  const graphene_point_t p{ float (x), float (y) };
  graphene_point_t to;
  check (gtk_widget_compute_point (w, GTK_WIDGET (d.window ()), &p, &to));
  const int scale = gtk_widget_get_scale_factor (w);
  send (std::format ("mousemove --window %1 {} {}", int (to.x * scale),
                     int (to.y * scale)));
}

int
main ()
{
  profile paths;
  g_set_prgname ("darktable");
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.hints", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  g_log_set_writer_func (popup_log, nullptr, nullptr);
  g_object_set (gtk_settings_get_default (), "gtk-enable-animations", false,
                nullptr);
  desktop d (app, paths.database);
  const auto file = paths.output / "chart.tif";
  write_chart (file);
  import_photos (d.store (), d.events (), std::array{ prepare_import (file) });
  wait ([&] { return !d.busy () && d.browse ().size () == 1; });
  check (d.open (d.browse ().page (0, 1).rows.front ().id));
  wait ([&] { return !d.busy () && d.editor ()->current (); });
  auto &room = *d.editor ();
  auto *canvas = room.canvas ();
  const auto initial = room.current ()->document.editor.current ();
  auto *label = d.panels ().widget ("hinter");
  check (label && GTK_IS_LABEL (label));
  const auto text = [&]
    { return std::string_view (gtk_label_get_text (GTK_LABEL (label))); };
  check (text ().empty ());
  check (room.panels ()->toggle ("crop", {}));
  wait ([&] { return canvas_mapping (canvas).has_value (); });
  gtk_test_widget_wait_for_draw (canvas);
  const auto edge = [&]
    {
      const auto p = canvas_mapping (canvas)->forward ({ 0, 1 });
      move (d, canvas, p.x, p.y);
      wait ([&] { return text ().contains ("keep aspect ratio"); });
    };
  edge ();
  check (text ().contains ("shift+drag") && !text ().contains ("<b>"));
  bypass_canvas (canvas, true);
  check (text ().empty ());
  bypass_canvas (canvas, false);
  check (text ().contains ("resize"));
  move (d, GTK_WIDGET (d.window ()), 42, 42);
  wait ([&] { return text ().empty (); });
  edge ();
  send ("key Escape");
  wait ([&] { return text ().empty (); });
  check (room.current ()->document.editor.current () == initial);
  d.show_side (panel_side::top_toolbar, false);
  wait ([&] { return text ().contains ("in current collection"); });
  d.show_side (panel_side::top_toolbar, true);
  wait ([&] { return text ().empty (); });
  check (room.add_operation ("exposure"));
  auto bound = room.current ();
  auto &editor = bound->document.editor;
  const auto id = editor.current ()->stack.front ().id;
  const auto named
      = rename_instance (*editor.current (), id, "<b>sea & sand</b>");
  check (named
         && bound->actions.send (editor.id (),
                                 apply_revision{ editor.current (), *named })
                == action_result::changed);
  check (room.panels ()->focus (id));
  d.settings ().set (masks::position, int (masks::placement::canvas));
  d.settings ().set (masks::folded, true);
  room.configure_masks ();
  const auto get = [&] (const char *name)
    {
      return find (GTK_WIDGET (d.window ()),
                   [name] (GtkWidget *w)
                     {
                       return !g_strcmp0 (gtk_widget_get_name (w), name)
                              && gtk_widget_get_mapped (w);
                     });
    };
  wait ([&] { return get ("mask-pin-left"); });
  auto *pin = get ("mask-pin-left");
  gtk_test_widget_wait_for_draw (pin);
  move (d, pin, gtk_widget_get_width (pin) * .5,
        gtk_widget_get_height (pin) * .5);
  wait ([&] { return text ().contains ("<b>sea & sand</b>"); });
  check (text ().contains ("click to show the panel here"));
  g_signal_emit_by_name (pin, "clicked");
  wait ([&] { return text ().empty () && get ("mask-path"); });
  g_signal_emit_by_name (get ("mask-path"), "clicked");
  move (d, canvas, gtk_widget_get_width (canvas) * .84,
        gtk_widget_get_height (canvas) * .55);
  wait ([&] { return text ().contains ("add sharp node"); });
  const auto choose = [&] (const char *tool)
    {
      wait ([&] { return get (tool) && !d.busy (); });
      g_signal_emit_by_name (get (tool), "clicked");
      run_for (.1);
      move (d, canvas, gtk_widget_get_width (canvas) * .8,
            gtk_widget_get_height (canvas) * .48);
      run_for (.1);
    };
  const auto last = [&]
    {
      const auto &masks = editor.current ()->masks;
      const auto &group = std::get<mask_group> (
          masks.at (*editor.current ()->stack.front ().coverage).value);
      return group.members.back ();
    };
  const auto wheel = [&] (const char *events)
    {
      send (events);
      run_for (.15);
    };
  const auto click = [&]
    {
      const auto size = editor.revisions ().size ();
      wheel ("click 1");
      wait (
          [&]
            {
              return !editor.dragging ()
                     && editor.revisions ().size () == size + 1;
            });
      return editor.current ()->masks.at (last ().child).value;
    };
  choose ("mask-circle");
  const auto before = editor.current ();
  const auto scale = canvas_magnification (canvas).scale;
  wheel ("click 4");
  check (canvas_magnification (canvas).scale == scale);
  wheel ("keydown Shift_L click 5 keyup Shift_L");
  wheel ("keydown Control_L click 5 keyup Control_L");
  check (editor.current () == before && text ().contains ("95%"));
  const auto circle = std::get<ellipse> (click ());
  check (std::abs (circle.rx - .05 / .97) < 1e-6 && circle.rx == circle.ry);
  check (std::abs (circle.border - .05 * .97) < 1e-6
         && last ().opacity == .95f);
  choose ("mask-ellipse");
  wheel ("keydown Control_L keydown Shift_L click 4 keyup Shift_L keyup "
         "Control_L");
  const auto oval = std::get<ellipse> (click ());
  check (std::abs (oval.angle - 99 * G_PI / 180) < 1e-6
         && last ().opacity == .95f);
  d.settings ().set (masks::forget_opacity, true);
  room.configure_masks ();
  choose ("mask-gradient");
  wheel ("click 4");
  wheel ("keydown Shift_L click 4 keyup Shift_L");
  wheel ("keydown Control_L click 5 keyup Control_L");
  const auto grad = std::get<gradient> (click ());
  check (std::abs (grad.curvature - .01) < 1e-6 && grad.width == .625f);
  check (last ().opacity == .95f);
  d.settings ().set (masks::scroll_down, true);
  choose ("mask-brush");
  wheel ("click 5");
  wheel ("keydown Shift_L click 4 keyup Shift_L");
  const auto brush = std::get<stroke> (click ());
  check (!brush.knots.empty ()
         && std::abs (brush.knots.front ().radius - .05 / .97) < 1e-6
         && std::abs (brush.knots.front ().hardness - .66 * .97) < 1e-6);
  check (last ().opacity == 1.f);
  choose ("mask-circle");
  const auto repeated = std::get<ellipse> (click ());
  check (repeated.rx == circle.rx && repeated.border == circle.border);
  check (d.show ("lighttable"));
  wait (
      [&]
        {
          return d.view () == "lighttable" && d.panels ().widget ("hinter");
        });
  check (!*gtk_label_get_text (GTK_LABEL (d.panels ().widget ("hinter"))));
  d.close ();
  wait ([&] { return !d.window (); });
}
