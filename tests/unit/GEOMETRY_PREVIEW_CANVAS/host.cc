/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/ashift/settings.h"
#include "ops/crop/settings.h"
#include "ops/flip/settings.h"
#include "ops/liquify/settings.h"
#include "session/prepare_import.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/settings.hpp"

#include <format>
#include <fstream>

using namespace dt;
using namespace dt::cases;
using namespace dt::ops;

int
main ()
{
  profile paths;
  g_set_prgname ("darktable");
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.geometry", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  g_log_set_writer_func (popup_log, nullptr, nullptr);
  g_object_set (gtk_settings_get_default (), "gtk-enable-animations", false,
                nullptr);
  const auto file = paths.output / "geometry.ppm";
  std::ofstream (file, std::ios::binary) << "P6\n128 96\n255\n"
                                         << std::string (128 * 96 * 3, 'z');
  desktop d (app, paths.database);
  const auto photo = import_source (d.store (), d.events (), file);
  auto document = document_session::open (d.store (), photo);
  auto image = *document.editor.current ();
  constexpr instance_id flip{ 1 }, turn{ 2 }, warp{ 3 }, crop{ 4 };
  image.stack
      = { { flip, flip_settings{ orientation::upright } },
          { turn, ashift_settings{ .rotation = 90, .cl = .25f, .cr = .75f } },
          { warp, liquify_settings{} },
          { crop, crop_settings{ .top = .25f, .bottom = .75f } } };
  document.editor.apply (valid (image));
  check (document.save (d.store (), d.events ()));
  wait ([&] { return !d.busy () && d.browse ().size () == 1; });
  check (d.open (photo));
  wait ([&] { return !d.busy () && d.editor ()->current (); });
  auto &room = *d.editor ();
  auto &panels = *room.panels ();
  auto &editor = room.current ()->document.editor;
  const auto initial = editor.current ();
  const auto proof
      = bind_target ({ DT_COLORSPACE_SRGB, "", DT_INTENT_PERCEPTUAL, 0, 203 });
  const auto expect = [&] (int width, int height)
    {
      wait (
          [&]
            {
              const auto frame = room.view ()->accepted ();
              return !d.busy () && frame && room.view ()->current (frame->id)
                     && frame->request->closure.root == editor.current ()
                     && frame->request->options.region
                            == pixel_rect{ 0, 0, width, height };
            });
      check (room.error ().empty ());
      return room.view ()->accepted ()->request;
    };
  const auto expect_proof = [&] (int width, int height)
    {
      room.set_proof (proof);
      wait (
          [&]
            {
              const auto frame = room.view ()->accepted ();
              return !d.busy () && frame && room.view ()->current (frame->id)
                     && frame->request->closure.root == editor.current ()
                     && frame->frame->display->proof.has_value ();
            });
      const auto &options = room.view ()->accepted ()->request->options;
      if (options.region != pixel_rect{ 0, 0, width, height })
        g_error ("proof is %d x %d, expected %d x %d", options.region.width,
                 options.region.height, width, height);
      check (!options.uncropped && options.unframed.empty ());
    };
  const auto color = room.layouts ().tab ();
  check (panels.focus (turn));
  const auto focused = expect (96, 128);
  check (focused->options.uncropped == turn
         && focused->options.unframed.contains (crop));
  expect_proof (48, 64);
  d.settings ().set (warp_interpolator, int (pixel_filter::bilinear));
  room.set_proof ({});
  check (expect (96, 128)->options.filters.warp == pixel_filter::bilinear);
  set_magnification (room.canvas (), { zoom_mode::fixed, .5 });
  check (expect (48, 64)->options.uncropped == turn);
  set_magnification (room.canvas (), { zoom_mode::fixed, 1 });
  expect (96, 128);
  check (panels.focus (warp));
  check (!expect (48, 64)->options.uncropped);
  check (editor.current () == initial);
  auto *point = panels.control (warp);
  check (point);
  g_signal_emit_by_name (point, "clicked");
  check (expect (48, 128)->options.unframed.contains (crop));
  auto *canvas = room.canvas ();
  set_magnification (canvas, { zoom_mode::fixed, 4 });
  const auto drag = [&] (point_in<space::shown> a, point_in<space::shown> b)
    {
      const auto before = editor.current ();
      gtk_test_widget_wait_for_draw (canvas);
      const auto at = [&] (point_in<space::shown> q)
        {
          const auto p = canvas_mapping (canvas)->forward (q);
          const graphene_point_t from{ float (p.x), float (p.y) };
          graphene_point_t to;
          check (gtk_widget_compute_point (canvas, GTK_WIDGET (d.window ()),
                                           &from, &to));
          const int scale = gtk_widget_get_scale_factor (canvas);
          return std::format ("mousemove --window %1 {} {} ",
                              int (to.x * scale), int (to.y * scale));
        };
      send ("windowfocus --sync " + at (a) + "mousedown 1");
      run_for (.1);
      send (at (b));
      run_for (.1);
      send ("mouseup 1");
      wait ([&] { return !d.busy () && editor.current () != before; });
    };
  const auto stored = [&]
    {
      const auto settings = present (find_instance (*editor.current (), warp))
                                .params.as<liquify_settings> ();
      check (settings.nodes.size () == 1);
      return settings.nodes.front ();
    };
  // after a quarter turn and removing 24 columns the point (20,60)
  // comes from (60,51), and the rightward stroke came from pointing up
  drag ({ 20, 60 }, { 28, 60 });
  const auto node = stored ();
  check (node.coordinates == control_space::original);
  check (std::abs (node.point * 128.f - warp_point (60.5f, 51.5f)) < 1);
  check (std::abs (node.strength * 128.f - warp_point (0, -8)) < 1);
  const auto orient = [&] (orientation value)
    {
      check (
          room.current ()->actions.send (
              editor.id (), replace_settings{ flip, flip_settings{ value } })
          == action_result::changed);
    };
  orient (orientation::right);
  expect (64, 96);
  check (stored () == node);
  // a second turn puts the same handle at (35,44). drag it four
  // pixels to the right, so its original moves to the left
  drag ({ 35, 44 }, { 39, 44 });
  check (std::abs (stored ().point * 128.f - warp_point (56.5f, 51.5f)) < 1);
  check (d.run ("undo"));
  expect (64, 96);
  check (stored () == node);

  auto *bar = d.panels ().widget ("modulegroups");
  auto *search = GTK_EDITABLE (
      find (bar, [] (GtkWidget *w) { return GTK_IS_SEARCH_ENTRY (w); }));
  check (search);
  panels.groups ().show (color);
  gtk_editable_set_text (search, "rotate and");
  check (panels.focus (turn));
  auto *rotation = panels.field (turn, "rotation");
  check (rotation && gtk_widget_get_mapped (rotation));
  expect (128, 96);
  orient (orientation::upright);
  expect (96, 128);
  check (present (find_instance (*editor.current (), turn)).params
         == present (find_instance (*initial, turn)).params);

  const auto edited = editor.current ();

  // a group switch clears the search without ending the focused tool
  check (d.run ("undo"));
  check (!*gtk_editable_get_text (search)
         && !gtk_widget_get_mapped (rotation));
  check (panels.focused () == turn);
  check (expect (128, 96)->options.uncropped == turn);
  check (d.run ("redo"));
  check (expect (96, 128)->options.uncropped == turn);
  gtk_editable_set_text (search, "rotate and");
  check (gtk_widget_get_mapped (rotation));
  panels.groups ().show (color);
  check (!gtk_widget_get_mapped (rotation) && panels.focused () == turn);
  check (expect (96, 128)->options.uncropped == turn);

  // clearing the field by hand releases a tool outside the group
  gtk_editable_set_text (search, "exposure");
  check (panels.focused () == turn);
  gtk_editable_set_text (search, "");
  check (!panels.focused ());
  check (!expect (48, 64)->options.uncropped);
  check (panels.focus (turn));
  gtk_editable_set_text (search, "rotate and");
  gtk_editable_set_text (search, "");
  check (gtk_widget_get_mapped (rotation) && panels.focused () == turn);
  check (expect (96, 128)->options.uncropped == turn);
  check (panels.toggle ("ashift", turn) && !panels.focused ());
  check (!expect (48, 64)->options.uncropped);
  check (editor.current () == edited);

  panels.groups ().show (module_view::active);
  check (panels.focus (turn));
  auto *enabled = find (room.page (panel_page::modules),
                        [&] (GtkWidget *w)
                          {
                            const auto *field
                                = gtk::attached<field_address> (w);
                            return GTK_IS_CHECK_BUTTON (w) && field
                                   && field->id == turn && field->key.empty ();
                          });
  check (enabled && gtk_widget_get_mapped (enabled));
  gtk_check_button_set_active (GTK_CHECK_BUTTON (enabled), false);
  check (!panels.focused ());
  check (d.run ("undo") && editor.current () == edited);
  check (!expect (48, 64)->options.uncropped);

  check (
      room.current ()->actions.send (editor.id (), set_enabled{ turn, false })
      == action_result::changed);
  check (panels.focus (turn));
  const auto disabled = expect (128, 96);
  check (!disabled->options.uncropped
         && disabled->options.unframed.contains (crop));
  expect_proof (128, 48);
  room.set_proof ({});
  check (expect (128, 96)->options.unframed.contains (crop));

  check (panels.toggle ("ashift", turn) && !panels.focused ());
  check (room.current ()->actions.send (editor.id (), delete_instance{ turn })
         == action_result::changed);
  check (panels.toggle ("ashift", {}));
  const auto dormant = panels.focused ();
  check (dormant && !find_instance (*editor.current (), *dormant)
         && !present (editor.control (*dormant)).enabled);
  check (expect (128, 96)->options.unframed.contains (crop));
  expect_proof (128, 48);
  room.set_proof ({});
  check (expect (128, 96)->options.unframed.contains (crop));
  d.close ();
  wait ([&] { return !d.window (); });
}
