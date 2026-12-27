/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/crop/settings.h"
#include "ops/exposure/settings.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include "ui/masks/resize.hpp"
#include "ui/views/darkroom.hpp"

#include <cmath>
#include <future>
#include <source_location>

using namespace dt;

namespace
{
void
_check (bool ok, std::source_location at = std::source_location::current ())
{
  if (!ok)
    g_error ("failed at %u", at.line ());
}
void
_wait (auto ready, std::source_location at = std::source_location::current ())
{
  const auto end = g_get_monotonic_time () + 5 * G_TIME_SPAN_SECOND;
  while (!ready () && g_get_monotonic_time () < end)
    {
      while (g_main_context_iteration (nullptr, false))
        {
        }
      g_usleep (1000);
    }
  _check (ready (), at);
}
GtkWidget *
_find (GtkWidget *root, std::string_view name)
{
  if (name == gtk_widget_get_name (root))
    return root;
  for (auto *w = gtk_widget_get_first_child (root); w;
       w = gtk_widget_get_next_sibling (w))
    if (auto *hit = _find (w, name))
      return hit;
  return nullptr;
}
}

int
main ()
{
  cases::profile profile;
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.panel", G_APPLICATION_NON_UNIQUE);
  _check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  catalog_store store (profile.database);
  edit_events events;
  work_queue workers{ 2 };
  auto file = profile.output / "sample.tif";
  {
    const auto output = cases::create_tiff (file);
    auto *t = output.get ();
    TIFFSetField (t, TIFFTAG_IMAGEWIDTH, 180);
    TIFFSetField (t, TIFFTAG_IMAGELENGTH, 256);
    TIFFSetField (t, TIFFTAG_ORIENTATION, 6);
    TIFFSetField (t, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB);
    TIFFSetField (t, TIFFTAG_BITSPERSAMPLE, 8);
    TIFFSetField (t, TIFFTAG_SAMPLESPERPIXEL, 3);
    TIFFSetField (t, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
    std::array<std::uint8_t, 540> row{};
    for (int y = 0; y < 256; ++y)
      _check (TIFFWriteScanline (t, row.data (), y) >= 0);
  }
  const auto id = import_source (store, events, file);
  auto saved = document_session::open (store, id);
  auto value = *saved.editor.current ();
  constexpr instance_id target{ 15 };
  value.working = DT_COLORSPACE_LIN_REC709;
  value.stack = { { target, exposure_settings{ 1 } },
                  { { 16 }, crop_settings{ .125f, .1f, .875f, .9f } } };
  saved.editor.apply (cases::valid (value));
  _check (saved.save (store, events));
  darkroom room (app, store, events, workers);
  gtk_window_set_title (room.window (), "mask-path-test");
  gtk_window_set_default_size (room.window (), 900, 480);
  _check (room.open (id));
  _wait ([&] { return !room.busy (); });
  auto bound = room.current ();
  auto &session = bound->document.editor;
  auto *canvas = room.canvas ();
  auto *window = GTK_WIDGET (room.window ());
  room.panels ()->show (panel_page::masks);
  auto path = [&] { return _find (window, "mask-path"); };
  _wait ([&] { return path () && gtk_widget_get_mapped (path ()); });
  auto settle = [&]
    {
      while (g_main_context_iteration (nullptr, false))
        {
        };
      gtk_test_widget_wait_for_draw (canvas);
    };
  auto run = [&] (const std::string &input)
    {
      const auto cmd
          = "xdotool search --onlyvisible --name ^mask-path-test$ " + input;
      int status;
      _check (g_spawn_command_line_sync (cmd.c_str (), nullptr, nullptr,
                                         &status, nullptr)
              && !status);
      settle ();
    };
  auto at = [&] (double x, double y)
    {
      const auto p = canvas_mapping (canvas).value ().forward ({ x, y });
      graphene_point_t start{ float (p.x), float (p.y) }, end;
      _check (gtk_widget_compute_point (canvas, window, &start, &end));
      const int scale = gtk_widget_get_scale_factor (canvas);
      return std::format (" mousemove --window %1 {} {} ",
                          std::lround (scale * end.x),
                          std::lround (scale * end.y));
    };
  auto click = [&]
    {
      g_signal_emit_by_name (path (), "clicked");
      settle ();
    };
  const auto bounds = canvas_mapping (canvas)->bounds;
  _check (bounds.width == 192 && bounds.height == 144);
  auto point = [&] (double x, double y)
    { return at (bounds.x + x - 32.5, bounds.y + y - 18.5); };
  auto resize = [&] { return _find (window, "mask-resize"); };
  auto offset
      = [&] { return gtk_spin_button_get_value (bauhaus::entry (resize ())); };
  auto current = [&]
    {
      const auto &forms = session.current ()->masks;
      const auto &group = std::get<mask_group> (
          forms.at (*session.current ()->stack.front ().coverage).value);
      return std::get<stroke> (forms.at (group.members.back ().child).value);
    };
  using vertices = std::vector<std::pair<int, int>>;
  for (auto zoom : { 1., 1.4 })
    {
      zoom_canvas (canvas,
                   canvas_mapping (canvas)->forward (
                       { bounds.x + 96., bounds.y + 72. }),
                   zoom);
      settle ();
      for (const auto &points :
           { vertices{ { 76, 52 }, { 180, 52 }, { 180, 128 }, { 76, 128 } },
             vertices{ { 76, 52 },
                       { 110, 52 },
                       { 110, 108 },
                       { 155, 108 },
                       { 155, 52 },
                       { 180, 52 },
                       { 180, 128 },
                       { 76, 128 } },
             vertices{ { 76, 52 },
                       { 110, 52 },
                       { 110, 86 },
                       { 150, 86 },
                       { 150, 52 },
                       { 180, 52 },
                       { 180, 128 },
                       { 150, 128 },
                       { 150, 94 },
                       { 110, 94 },
                       { 110, 128 },
                       { 76, 128 } } })
        {
          auto prior = session.current ();
          click ();
          std::string draw = "keydown ctrl";
          for (auto [x, y] : points)
            draw += point (x, y) + "click 1";
          run (draw + " keyup ctrl click 3");
          _wait (
              [&]
                {
                  return session.current () != prior && resize ()
                         && !room.busy ();
                });
          const auto baseline = current ();
          _check (baseline.knots.size () == points.size ());
          _check (std::abs (baseline.knots.front ().point.x * 256 - 76) < 1
                  && std::abs (baseline.knots.front ().point.y * 180 - 52)
                         < 1);
          const auto count = session.revisions ().size ();
          const auto over = point (91, 90);
          run (over + "click 4");
          _wait ([&] { return !room.busy () && offset () == 2; });
          auto grown = current ();
          _check (session.revisions ().size () == count + 1
                  && masks::path_extent (grown, { 0, 0, 256, 180 })
                         > masks::path_extent (baseline, { 0, 0, 256, 180 }));
          run (over + "click 5");
          _wait ([&] { return !room.busy () && offset () == 0; });
          _check (current () == baseline);
          gtk_spin_button_set_value (bauhaus::entry (resize ()), -8);
          _wait (
              [&]
                {
                  return !room.busy () && current () != baseline
                         && offset () == -8;
                });
          const auto inset = current ();
          _check (masks::path_extent (inset, { 0, 0, 256, 180 }) < 93);
          _check (session.revisions ().size () == count + 3);
          gtk_spin_button_set_value (bauhaus::entry (resize ()), -150);
          _wait ([&] { return !room.busy () && offset () == -8; });
          _check (current () == inset
                  && session.revisions ().size () == count + 3);
          room.history (false);
          _wait ([&] { return !room.busy () && current () == baseline; });
          std::promise<void> release;
          auto hold = [gate = release.get_future ().share ()] (std::stop_token)
            { gate.wait (); };
          auto one = workers.submit (hold), two = workers.submit (hold);
          run (over + "click 4");
          _check (room.busy ());
          _check (room.key (GDK_KEY_Escape, {}));
          release.set_value ();
          _wait ([&] { return !room.busy (); });
          _check (current () == baseline);
        }
    }
}
