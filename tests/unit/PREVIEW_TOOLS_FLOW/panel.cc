/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/channelmixerrgb/panel.hpp"
#include "ops/colormapping/settings.h"
#include "ops/crop/settings.h"
#include "ops/denoiseprofile/settings.h"
#include "ops/flip/settings.h"
#include "tests/unit/COLOR_BOUNDARY/check.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/settings.hpp"
#include "ui/views/darkroom.hpp"

#include <semaphore>

using namespace dt;
using namespace dt::ops;
using namespace dt::ops::calibration;
using cases::check;

namespace
{
constexpr instance_id mapping{ 3 }, mixer{ 2 }, noise{ 1 };

void
_write (const std::filesystem::path &path, bool swap)
{
  const auto file = cases::create_tiff (path);
  auto *t = file.get ();
  TIFFSetField (t, TIFFTAG_IMAGEWIDTH, 120);
  TIFFSetField (t, TIFFTAG_IMAGELENGTH, 80);
  TIFFSetField (t, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB);
  TIFFSetField (t, TIFFTAG_SAMPLEFORMAT, SAMPLEFORMAT_IEEEFP);
  TIFFSetField (t, TIFFTAG_BITSPERSAMPLE, 32);
  TIFFSetField (t, TIFFTAG_SAMPLESPERPIXEL, 3);
  TIFFSetField (t, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
  for (int y = 0; y < 80; ++y)
    {
      std::array<float, 360> row;
      for (int x = 0; x < 120; ++x)
        {
          row[3 * x] = swap ? .8f : .2f;
          row[3 * x + 1] = .4f * (1 + x / 60);
          row[3 * x + 2] = .15f * (1 + y / 40);
        }
      check (TIFFWriteScanline (t, row.data (), y) >= 0);
    }
}

GtkWidget *
_button (GtkWidget *root, const char *label)
{
  if (GTK_IS_BUTTON (root))
    {
      const auto *s = gtk_button_get_label (GTK_BUTTON (root));
      if (s && std::string_view (s) == label)
        return root;
      if (!s)
        {
          g_autofree char *mismatch = gtk_test_accessible_check_property (
              GTK_ACCESSIBLE (root), GTK_ACCESSIBLE_PROPERTY_LABEL, label, -1);
          if (!mismatch)
            return root;
        }
    }
  for (auto *child = gtk_widget_get_first_child (root); child;
       child = gtk_widget_get_next_sibling (child))
    if (auto *b = _button (child, label))
      return b;
  return nullptr;
}

void
_wait (darkroom &room,
       std::source_location where = std::source_location::current ())
{
  const auto end = g_get_monotonic_time () + 15 * G_TIME_SPAN_SECOND;
  do
    {
      while (g_main_context_iteration (nullptr, false))
        {
        }
      if (!room.busy ())
        break;
      g_usleep (1000);
    }
  while (g_get_monotonic_time () < end);
  if (!room.error ().empty ())
    g_printerr ("%s\n", room.error ().c_str ());
  check (!room.busy () && room.error ().empty (), where);
}

void
_second_press (GtkWidget *canvas)
{
  g_autoptr (GListModel) all = gtk_widget_observe_controllers (canvas);
  GtkGestureClick *click = nullptr;
  GtkGestureDrag *drag = nullptr;
  for (guint i = 0; i < g_list_model_get_n_items (all); ++i)
    {
      g_autoptr (GObject) item = G_OBJECT (g_list_model_get_item (all, i));
      if (!GTK_IS_GESTURE_SINGLE (item)
          || gtk_gesture_single_get_button (GTK_GESTURE_SINGLE (item))
                 != GDK_BUTTON_PRIMARY)
        continue;
      if (GTK_IS_GESTURE_DRAG (item))
        drag = GTK_GESTURE_DRAG (item);
      if (GTK_IS_GESTURE_CLICK (item))
        click = GTK_GESTURE_CLICK (item);
    }
  check (click && drag);
  g_signal_emit_by_name (click, "pressed", 2, 20., 20.);
  g_signal_emit_by_name (drag, "drag-begin", 20., 20.);
  g_signal_emit_by_name (drag, "drag-end", 2., 2.);
}

void
_test (GtkWindow *window, const cases::profile &paths)
{
  catalog_store store (paths.database);
  edit_events events;
  work_queue workers;
  settings_store prefs (paths.config / "darktablerc");
  const auto source = paths.output / "source.tif",
             target = paths.output / "target.tif";
  _write (source, false);
  _write (target, true);
  const auto first = import_source (store, events, source);
  const auto second = import_source (store, events, target);
  {
    auto doc = document_session::open (store, first);
    auto root = *doc.editor.current ();
    root.working = DT_COLORSPACE_LIN_REC709;
    root.stack = {
      { noise, denoiseprofile_settings{ .mode = denoise_mode::variance,
                                        .shadows = 0 } },
      { .id = mixer,
        .params
        = channelmixerrgb_settings{ .illuminant = scene_illuminant::pipeline,
                                    .adaptation = calibration_space::rgb,
                                    .red = { 0, 1, 0 },
                                    .green = { 1, 0, 0 },
                                    .checker_box = checker_request{}.corners },
        .opacity = 0 },
      { mapping, colormapping_settings{ .n = 1 }, false },
      { { 4 }, flip_settings{ orientation::right } },
      { { 5 }, crop_settings{ .125f, .125f, .875f, .875f } }
    };
    doc.editor.apply (cases::valid (root));
    check (doc.save (store, events));
  }
  darkroom room ({ .window = window, .preferences = &prefs }, store, events,
                 workers, std::make_shared<render_dispatch> ());
  gtk_window_set_child (window, room.widget ());
  gtk_window_present (window);
  check (room.open (first));
  _wait (room);
  const auto variance = [&]
    {
      auto *root = gtk_widget_get_parent (room.panels ()->control (noise));
      return GTK_LABEL (gtk_widget_get_last_child (
          gtk_widget_get_last_child (gtk_widget_get_last_child (root))));
    };
  check (std::string_view (gtk_label_get_text (variance ())).empty ());
  prefs.override (
      "plugins/darkroom/denoiseprofile/show_compute_variance_mode=true");
  room.set_panels (editor_panels ());
  _wait (room);
  auto value = gtk::hold (variance ());
  check (!std::string_view (gtk_label_get_text (value.get ())).empty ());
  check (std::stof (gtk_label_get_text (value.get ())) > 0);
  auto *root = room.panels ()->control (mixer);
  while (root && !gtk::attached<checker_host> (root))
    root = gtk_widget_get_parent (root);
  check (root != nullptr);
  auto &host = *gtk::attached<checker_host> (root);
  check (bool (host.request));
  bool delivered = false;
  auto illuminate = host.illuminant;
  host.illuminant = [&] (std::optional<triple> light)
    {
      check (!light);
      delivered = true;
      illuminate (light);
    };
  room.observe ({});
  _wait (room);
  check (delivered);
  host.illuminant = illuminate;
  const auto measure = [&] (bool validate)
    {
      std::optional<checker_reading> result;
      host.request ({ .validate = validate },
                    [&] (checker_reading v) { result = std::move (v); });
      _wait (room);
      check (result && result->working == DT_COLORSPACE_LIN_REC709);
      const auto &v = result->sums.front ();
      check (v[3] > 0 && v[0] > 0 && v[1] > 0);
      return v;
    };
  const auto in = measure (false), out = measure (true);
  check (in[0] < in[1]);
  cases::close (in[0], out[1], 1e-4);
  cases::close (in[1], out[0], 1e-4);
  auto *controls = GTK_EXPANDER (gtk_widget_get_last_child (root));
  gtk_expander_set_expanded (controls, true);
  auto *validate = _button (root, "validate");
  check (validate);
  const auto &editor = room.current ()->document.editor;
  const auto calibration = [&]
    {
      return present (find_instance (*editor.current (), mixer))
          .params.as<channelmixerrgb_settings> ();
    };
  const auto before = editor.current ();
  _second_press (room.canvas ());
  check (editor.current () == before);
  auto expected = calibration ();
  // the 80 x 120 rotated frame loses 10 columns and 15 rows at each edge
  expected.checker_box = { 25.f / 120, .75f, 25.f / 120, .25f,
                           95.f / 120, .25f, 95.f / 120, .75f };
  g_signal_emit_by_name (validate, "clicked");
  _wait (room);
  auto *report = GTK_LABEL (
      gtk_widget_get_prev_sibling (gtk_widget_get_parent (validate)));
  check (std::string_view (gtk_label_get_text (report))
             .starts_with ("Profile quality report:"));
  auto placed = calibration ();
  for (int i = 0; i < 8; ++i)
    cases::close (placed.checker_box[i], expected.checker_box[i], 1e-6);
  expected.checker_box = placed.checker_box;
  check (expected == placed);
  const auto saved = editor.current ();
  _second_press (room.canvas ());
  check (std::string_view (gtk_label_get_text (report)).empty ());
  check (editor.current () == saved);
  g_signal_emit_by_name (validate, "clicked");
  _wait (room);
  check (editor.current () == saved);
  room.observe ({});
  check (std::string_view (gtk_label_get_text (report)).empty ());
  _wait (room);
  int starts = 0, ends = 0;
  const auto replacement = claim_canvas (
      room.canvas (),
      { .drag = [&] (drag_phase phase, pointer_sample, const canvas_frame &)
          {
            starts += phase == drag_phase::begin;
            ends += phase == drag_phase::end;
            return true;
          } });
  check (!gtk_expander_get_expanded (controls));
  _second_press (room.canvas ());
  check (starts == 1 && ends == 1);
  replacement->release ();
  auto *acquire
      = _button (gtk_widget_get_parent (room.panels ()->control (mapping)),
                 "acquire as source");
  check (acquire && gtk_widget_get_sensitive (acquire));
  std::binary_semaphore gate (0);
  const auto blocked
      = workers.submit ([&] (std::stop_token) { gate.acquire (); });
  check (blocked.has_value ());
  bool stale = false;
  host.request ({}, [&] (checker_reading) { stale = true; });
  g_signal_emit_by_name (acquire, "clicked");
  room.observe ({});
  check (std::string_view (gtk_label_get_text (value.get ())).empty ());
  gate.release ();
  _wait (room);
  check (!stale);
  const auto stored
      = present (find_instance (*room.current ()->document.editor.current (),
                                mapping))
            .params.as<colormapping_settings> ();
  check (stored.source.clusters.size () == 1
         && stored.source.clusters[0].weight == 1);
  check (room.open (second));
  check (std::string_view (gtk_label_get_text (value.get ())).empty ());
  _wait (room);
  const auto defaults = room.new_settings (colormapping_settings::name)
                            .as<colormapping_settings> ();
  check (defaults.n == 1 && defaults.source == stored.source
         && defaults.target.clusters.empty ());
  check (room.add_operation (defaults));
  _wait (room);
  const auto &doc = room.current ()->document;
  const auto step
      = cases::step<colormapping_settings> (*doc.editor.current ()).id;
  auto *take = _button (gtk_widget_get_parent (room.panels ()->control (step)),
                        "acquire as target");
  check (take && gtk_widget_get_sensitive (take));
  g_signal_emit_by_name (take, "clicked");
  _wait (room);
  const auto pair = present (find_instance (*doc.editor.current (), step))
                        .params.as<colormapping_settings> ();
  check (pair.active () && pair.source == stored.source
         && pair.target != stored.source);
  auto *replace
      = _button (gtk_widget_get_parent (room.panels ()->control (step)),
                 "acquire as source");
  check (replace);
  auto delayed = workers.submit ([&] (std::stop_token) { gate.acquire (); });
  check (delayed.has_value ());
  g_signal_emit_by_name (replace, "clicked");
  check (room.open (first));
  gate.release ();
  _wait (room);
  check (room.new_settings (colormapping_settings::name)
             .as<colormapping_settings> ()
             .source
         == stored.source);
  gtk_window_set_child (window, nullptr);
}
}

int
main ()
{
  cases::profile paths;
  gtk_init ();
  auto *window = GTK_WINDOW (gtk_window_new ());
  gtk_window_set_default_size (window, 600, 400);
  _test (window, paths);
  gtk_window_destroy (window);
}
