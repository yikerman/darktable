/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include "ui/views/darkroom.hpp"

#include <cmath>
#include <semaphore>
#include <source_location>

using namespace dt;
namespace
{
void
_check (bool ok,
        std::source_location caller = std::source_location::current ())
{
  if (!ok)
    g_error ("failed at %u", caller.line ());
}

void
_wait (auto ready,
       std::source_location caller = std::source_location::current ())
{
  const auto end = g_get_monotonic_time () + 8 * G_TIME_SPAN_SECOND;
  while (!ready () && g_get_monotonic_time () < end)
    {
      while (g_main_context_iteration (nullptr, false))
        {
        }
      g_usleep (1000);
    }
  _check (ready (), caller);
}

void
_projection ()
{
  const rect_in<space::input> bounds{ 0, 0, 32, 32 };
  for (bool warped : { false, true })
    {
      const transform<space::input, space::shown> map{
        { 0, 0, 16, 12 },
        {},
        [warped] (point_in<space::shown> p)
          {
            const double s = p.x + .5, t = p.y + .5;
            const double cross = warped ? (s - 4) * (t - 3) : 0;
            return point_in<space::input>{
              19.5 + (3 * s - 4 * t) / 5 + cross / 8,
              9.5 + (4 * s + 3 * t) / 5 + cross / 16
            };
          }
      };
      for (int scale : { 1, 2 })
        for (double device : { .375, 1., 2. })
          for (bool reversed : { true, false })
            {
              const canvas_transform screen{
                map.bounds, {}, { 19, 11 }, device / scale
              };
              const auto corner = [&] (double x, double y)
                {
                  const auto p = screen.reverse (
                      { 19 + x * device / scale, 11 + y * device / scale });
                  return pixel_point{ (p.x + .5) / 16, (p.y + .5) / 12 };
                };
              sample_box box{ corner (4, 3), corner (12, 9) };
              if (reversed)
                std::swap (box.start, box.end);
              const auto region = box.region (map, bounds);
              _check (region
                      == (warped ? pixel_rect{ 17, 16, 8, 8 }
                                 : pixel_rect{ 17, 16, 5, 7 }));
              _check (!box.region (map, { 0, 0, 10, 10 }));
            }
    }
}
struct panel
{
  panel_context context;
  std::array<GtkWidget *, 2> controls{};
};
panel_content
_probe (const panel_context &context, instance_id)
{
  auto *row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);
  auto &test = gtk::attach<panel> (row, context);
  for (auto &button : test.controls)
    {
      button = gtk_button_new_with_label ("pick");
      gtk_box_append (GTK_BOX (row), button);
    }
  return { row, {}, {}, row };
}
}

int
main ()
{
  cases::profile paths;
  _projection ();
  auto *app = gtk_application_new ("org.darktable.test.inspect",
                                   G_APPLICATION_NON_UNIQUE);
  _check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  {
    catalog_store store (paths.database);
    edit_events events;
    work_queue workers;
    const auto file = paths.output / "chart.tif";
    cases::write_chart (file);
    const auto photo = import_source (store, events, file);
    const instance_id target{ 1 };
    auto doc = document_session::open (store, photo);
    auto root = *doc.editor.current ();
    root.working = DT_COLORSPACE_LIN_REC709;
    root.stack = { { target, exposure_settings{ 1 } } };
    doc.editor.apply (cases::valid (root));
    _check (doc.save (store, events));
    darkroom room (app, store, events, workers);
    const std::array defs{ panel_definition{ "exposure", "exposure",
                                             _probe } };
    room.set_panels (defs);
    _check (room.open (photo));
    const auto ready = [&] { return !room.busy () && room.error ().empty (); };
    _wait (ready);
    auto *canvas = room.canvas ();
    gtk_test_widget_wait_for_draw (canvas);
    _wait (ready);
    const int scale = gtk_widget_get_scale_factor (canvas);
    const double w = gtk_widget_get_width (canvas),
                 h = gtk_widget_get_height (canvas);
    const auto check_fit = [&] (double border)
      {
        _check (
            std::abs (canvas_mapping (canvas)->scale
                      - std::min ((w - 2 * border) / 5, (h - 2 * border) / 3))
            < 1e-8);
      };
    check_fit (10);
    configure_canvas (canvas, { .margin = 0 });
    check_fit (0);
    set_assessment (canvas, true);
    check_fit (std::floor (.2 * std::min (w, h)));
    set_assessment (canvas, false);
    for (double level : { .5, 1., 2., 4., 8., 16. })
      {
        set_magnification (canvas, { zoom_mode::fixed, level });
        _wait (ready);
        const auto map = canvas_mapping (canvas).value ();
        _check (std::abs (map.scale * map.grid.scale * scale - level) < 1e-7);
        _check (map.grid.scale == std::min (level, 1.));
        if (level == 1.)
          {
            _check (
                std::abs ((map.forward ({ 1, 0 }).x - map.forward ({ 0, 0 }).x)
                              * scale
                          - 1)
                < 1e-7);
            _check (std::round (map.origin.x * scale) == map.origin.x * scale);
          }
      }
    fit_canvas (canvas);
    _wait (ready);
    _check (room.panels ()->focus (target));
    auto *row = room.panels ()->control (target);
    gtk_test_widget_wait_for_draw (row);
    auto &test = present (gtk::attached<panel> (row));
    std::vector<picked_colors> readings;
    const auto arm = [&] (unsigned control)
      {
        test.context.pick_area ({ test.controls.at (control), target,
                                  measurement_space::working, false,
                                  sample_extent::area, true },
                                [&]
                                  {
                                    return [&] (const picked_colors &v)
                                      { readings.push_back (v); };
                                  });
      };
    arm (0);
    _wait (ready);
    _check (readings.size () == 1);
    const auto first = readings.front ();
    // [0,4) by [0,2) covers the eight samples at top left
    for (int c = 0; c < 3; ++c)
      {
        double mean = 0;
        for (auto i : { 0, 1, 2, 3, 5, 6, 7, 8 })
          mean += cases::chart[i][c] / 8;
        _check (std::abs (first.input.mean[c] - mean) < 1e-5);
        _check (std::abs (present (first.output).mean[c] - 2 * mean) < 1e-5);
      }
    std::binary_semaphore entered (0), release (0);
    const auto hold = [&]
      {
        (void)workers.submit (
            [&] (std::stop_token)
              {
                entered.release ();
                release.acquire ();
                return 0;
              });
        entered.acquire ();
      };
    hold ();
    arm (1);
    const auto proof = bind_target (
        { DT_COLORSPACE_SRGB, "", DT_INTENT_PERCEPTUAL, 0, 203 });
    room.set_proof (proof);
    zoom_canvas (room.canvas (), { 50, 50 }, 1.5);
    _check (room.busy ());
    release.release ();
    _wait (ready);
    _check (readings.size () == 2
            && readings.back ().input.mean == first.input.mean);
    hold ();
    arm (0);
    _check (room.key (GDK_KEY_Escape, {}));
    release.release ();
    _wait (ready);
    _check (readings.size () == 2);
    hold ();
    arm (1);
    _check (room.open (photo));
    release.release ();
    _wait (ready);
    _check (readings.size () == 2);
    const auto accepted = room.current ()->document.editor.current ();
    auto *samples = room.color_picker ();
    auto *header = gtk_widget_get_first_child (samples);
    auto *button = gtk_widget_get_first_child (header);
    auto *add = gtk_widget_get_last_child (header);
    auto *row1 = gtk_widget_get_next_sibling (header);
    auto *label = GTK_LABEL (gtk_widget_get_last_child (row1));
    g_signal_emit_by_name (button, "clicked");
    _wait (ready);
    const auto sampled = std::string (gtk_label_get_text (label));
    _check (!sampled.empty () && gtk_widget_get_sensitive (add));
    g_signal_emit_by_name (add, "clicked");
    _wait (ready);
    room.set_warnings (gamut_warning{}, raw_warning{});
    room.set_peaking (true);
    _wait (ready);
    _check (room.view ()->accepted ()->frame->warnings.has_value ());
    _check (sampled == gtk_label_get_text (label));
    _check (accepted == room.current ()->document.editor.current ());
    room.set_peaking (false);
    room.set_warnings ({}, {});
    _wait (ready);
    _check (!room.view ()->accepted ()->frame->warnings);
    _check (sampled == gtk_label_get_text (label));
    _check (room.key (GDK_KEY_Escape, {}));
  }
  g_object_unref (app);
}
