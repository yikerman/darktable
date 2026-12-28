/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/graduatednd/settings.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/RECIPES/menu.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/gtk_ffi.hpp"

#include <format>

using namespace dt;
using namespace dt::cases;
using ops::graduatednd_settings;

namespace
{
void
_write (const std::filesystem::path &path)
{
  constexpr int patch = 48;
  const auto file = create_tiff (path);
  auto *t = file.get ();
  TIFFSetField (t, TIFFTAG_IMAGEWIDTH, chart_region.width * patch);
  TIFFSetField (t, TIFFTAG_IMAGELENGTH, chart_region.height * patch);
  TIFFSetField (t, TIFFTAG_SAMPLESPERPIXEL, 3);
  TIFFSetField (t, TIFFTAG_BITSPERSAMPLE, 32);
  TIFFSetField (t, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB);
  TIFFSetField (t, TIFFTAG_SAMPLEFORMAT, SAMPLEFORMAT_IEEEFP);
  TIFFSetField (t, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
  for (int y = 0; y < chart_region.height * patch; ++y)
    {
      std::array<float, chart_region.width * patch * 3> row;
      auto out = row.begin ();
      for (int x = 0; x < chart_region.width * patch; ++x)
        out = std::copy_n (
            chart[y / patch * chart_region.width + x / patch].begin (), 3,
            out);
      check (TIFFWriteScanline (t, row.data (), y) >= 0);
    }
}

std::string
_move (GtkWidget *w, pixel_point p)
{
  const graphene_point_t local{ float (p.x), float (p.y) };
  graphene_point_t root;
  check (gtk_widget_compute_point (w, GTK_WIDGET (gtk_widget_get_root (w)),
                                   &local, &root));
  const int scale = gtk_widget_get_scale_factor (w);
  return std::format ("mousemove --window %1 {} {} ",
                      int (std::round (scale * root.x)),
                      int (std::round (scale * root.y)));
}
}

int
main ()
{
  profile paths;
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.graduation", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  g_log_set_writer_func (popup_log, nullptr, nullptr);
  const auto file = paths.output / "test.tif";
  _write (file);
  catalog_store store (paths.database);
  edit_events events;
  const auto id = import_source (store, events, file);
  constexpr instance_id target{ 460 };
  auto doc = document_session::open (store, id);
  auto initial = *doc.editor.current ();
  initial.stack.emplace_back (target, graduatednd_settings{});
  doc.editor.apply (valid (initial));
  check (doc.save (store, events));

  desktop d (app, paths.database);
  const int scale = gtk_widget_get_scale_factor (GTK_WIDGET (d.window ()));
  gtk_window_set_default_size (d.window (), 1200 / scale, 900 / scale);
  wait ([&] { return !d.busy (); });
  check (d.open (id));
  wait ([&] { return d.editor ()->current () && !d.busy (); });
  if (scale > 1)
    {
      d.show_side (panel_side::left, false);
      run_for (.35);
    }
  auto *room = d.editor ();
  auto *panels = room->panels ();
  auto &editor = room->current ()->document.editor;
  auto *canvas = room->canvas ();
  const auto current = [&]
    {
      return find_instance (*editor.current (), target)
          ->params.as<graduatednd_settings> ();
    };
  const auto ready
      = [&] { return !d.busy () && canvas_mapping (canvas).has_value (); };
  wait (ready);
  send ("windowfocus --sync");

  // existing tools still receive a single secondary press at its location
  std::vector<pointer_sample> clicks;
  {
    const auto probe = claim_canvas (
        canvas, { .secondary = [&] (pointer_sample p, const canvas_frame &)
                    { clicks.push_back (p); } });
    const auto map = *canvas_mapping (canvas);
    const pixel_point hit{ map.origin.x + 35, map.origin.y + 35 };
    send (_move (canvas, hit) + "mousedown 3");
    wait ([&] { return clicks.size () == 1; });
    check (clicks[0].button == GDK_BUTTON_SECONDARY
           && std::hypot (clicks[0].x - hit.x, clicks[0].y - hit.y) <= 1);
    send (_move (canvas, { hit.x + 30, hit.y + 12 }) + "mouseup 3");
    run_for (.05);
    check (clicks.size () == 1
           && canvas_mapping (canvas)->origin == map.origin);
  }

  check (panels->focus (target));
  wait ([&] { return panels->control (target) != nullptr; });
  auto *rotation = panels->field (target, "rotation");
  auto *density = panels->field (target, "density");
  auto *hardness = panels->field (target, "hardness");
  auto *hue = panels->field (target, "hue");
  auto *saturation = panels->field (target, "saturation");
  check (rotation && density && hardness && hue && saturation
         && !panels->field (target, "offset"));
  check (panels->focused () == target);
  wait (ready);
  const auto move = [&] (double x, double y)
    {
      const auto map = *canvas_mapping (canvas);
      return _move (canvas,
                    { map.origin.x + x * map.bounds.width * map.scale,
                      map.origin.y + y * map.bounds.height * map.scale });
    };

  const auto n = editor.revisions ().size ();
  const auto baseline = editor.current ();
  send (move (.9, .5) + "click 1");
  run_for (.05);
  check (editor.current () == baseline && editor.revisions ().size () == n);
  send (move (.1, .5) + "sleep .08 mousedown 1 sleep .08 " + move (.3, .27)
        + "sleep .08 mouseup 1");
  wait ([&] { return current ().rotation > 18 && ready (); });
  const auto tilted = current ();
  check (tilted.rotation < 24 && tilted.density == 1
         && editor.revisions ().size () == n + 1);
  check (d.run ("undo") && editor.current () == baseline);
  bauhaus::open_editor (rotation);
  auto *entry = bauhaus::entry (rotation);
  wait ([&] { return gtk_widget_get_mapped (GTK_WIDGET (entry)); });
  send ("key ctrl+a");
  send (std::format ("type {:.2f}", tilted.rotation));
  send ("key Return");
  wait (
      [&]
        {
          return std::abs (current ().rotation - tilted.rotation) <= .0051
                 && ready ();
        });
  check (current ().density == 1 && current ().offset == 50);

  send (move (.13, .2) + "mousedown 3 sleep .08 " + move (.83, .55)
        + "sleep .08 mouseup 3");
  wait ([&] { return current ().rotation > 25 && ready (); });
  const auto drawn = current ();
  check (std::abs (drawn.rotation - 26.565) < .7 && drawn.density == 1);
  const auto painted = editor.current ();
  send (move (.83, .55) + "sleep .08 mousedown 1 sleep .08 " + move (.79, .57)
        + "sleep .08 mouseup 1");
  wait ([&] { return current ().rotation > 28 && ready (); });
  check (std::abs (current ().rotation - 29.275) < .7
         && current ().density == drawn.density);
  check (d.run ("undo") && editor.current () == painted);
  wait (ready);
  const auto mid_y = .375;
  send (move (.48, mid_y) + "sleep .08 mousedown 1 sleep .08 "
        + move (.48, mid_y + .2) + "sleep .08 mouseup 1");
  wait ([&] { return current ().offset > drawn.offset + 10 && ready (); });
  check (current ().rotation == drawn.rotation && current ().density == 1);

  send (move (.48, .5) + "keydown ctrl click 4");
  wait ([&] { return current ().density == 1.1f && ready (); });
  check (current ().hardness == 0);
  send ("keyup ctrl keydown shift click 4");
  wait ([&] { return current ().hardness == 1 && ready (); });
  send ("keyup shift");
  check (current ().density == 1.1f);

  const auto before_cancel = editor.current ();
  send (move (.15, .18) + "mousedown 3 sleep .08 " + move (.7, .9));
  run_for (.05);
  send ("key Escape mouseup 3");
  run_for (.05);
  check (editor.current () == before_cancel);
  const auto before_click = editor.revisions ().size ();
  send (move (.6, .2) + "click 3");
  wait ([&] { return current ().rotation == -90 && ready (); });
  check (std::abs (current ().offset - 60) < .5 && current ().density == 1.1f
         && editor.revisions ().size () == before_click + 1);
  check (d.run ("undo") && editor.current () == before_cancel);
  wait (ready);

  const auto choose = [&] (const char *caption)
    {
      auto *menu = panels->menu (target);
      check (menu && cases::activate_preset (menu, caption));
    };
  choose ("tinted | blue ND2 (soft)");
  wait ([&] { return current ().hue == .663415f && ready (); });
  check (std::abs (gtk_spin_button_get_value (bauhaus::entry (hue))
                   - 360 * .663415f)
         < .02);
  check (gtk_spin_button_get_value (bauhaus::entry (saturation)) == 50);
  auto *menu = panels->menu (target);
  check (menu && !cases::activate_preset (menu, "reset"));
  auto *header
      = gtk_widget_get_parent (gtk_widget_get_parent (GTK_WIDGET (menu)));
  auto *reset = find (header,
                      [] (GtkWidget *w)
                        {
                          const auto *tip = gtk_widget_get_tooltip_text (w);
                          return GTK_IS_BUTTON (w) && tip
                                 && std::string_view (tip).starts_with (
                                     "reset parameters");
                        });
  check (reset);
  auto held_menu = gtk::hold (menu);
  send ("key Escape");
  wait ([&] { return !gtk_widget_get_parent (GTK_WIDGET (menu)); });
  check (gtk_widget_grab_focus (reset));
  send ("key space");
  const auto defaults = operation_values (graduatednd_settings{});
  const auto reset_done = [&]
    {
      return find_instance (*editor.current (), target)->params == defaults
             && ready ();
    };
  wait (reset_done);
  check (gtk_spin_button_get_value (bauhaus::entry (rotation)) == 0
         && gtk_spin_button_get_value (bauhaus::entry (hardness)) == 0
         && gtk_spin_button_get_value (bauhaus::entry (density)) == 1
         && gtk_spin_button_get_value (bauhaus::entry (hue)) == 0);
  check (d.run ("undo") && current ().hue == .663415f);
  wait (ready);
  menu = panels->menu (target);
  check (menu);
  wait ([&] { return gtk_widget_get_mapped (GTK_WIDGET (menu)); });
  send ("key ctrl+r");
  wait (reset_done);
  send ("key Escape");
  check (d.run ("undo") && current ().hue == .663415f);
  wait (ready);
  const auto saved = editor.current ();

  auto held = gtk::hold (rotation);
  check (panels->focus (target));
  send (move (.15, .18) + "mousedown 3 sleep .08 " + move (.7, .9));
  run_for (.05);
  check (d.show ("lighttable"));
  send ("mouseup 3");
  wait ([&] { return !d.editor () && !d.busy (); });
  gtk_spin_button_set_value (bauhaus::entry (held.get ()), 7);
  check (*document_session::open (store, id).editor.current () == *saved);
  gtk_window_close (d.window ());
}
