/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/ashift/settings.h"
#include "ops/crop/settings.h"
#include "ops/exposure/settings.h"
#include "ops/flip/settings.h"
#include "tests/unit/COLOR_BOUNDARY/check.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include "ui/views/darkroom.hpp"

#include <semaphore>

using namespace dt;
using namespace dt::ops;
using cases::check;

namespace
{
void
_wait (auto ready, std::source_location at = std::source_location::current ())
{
  const auto deadline = g_get_monotonic_time () + 15 * G_TIME_SPAN_SECOND;
  do
    {
      while (g_main_context_iteration (nullptr, false))
        {
        }
      if (ready ())
        return;
      g_usleep (1000);
    }
  while (g_get_monotonic_time () < deadline);
  check (false, at);
}

void
_stripes (const std::filesystem::path &path)
{
  auto file = cases::create_tiff (path);
  auto *t = file.get ();
  constexpr int width = 360, height = 240;
  TIFFSetField (t, TIFFTAG_IMAGEWIDTH, width);
  TIFFSetField (t, TIFFTAG_IMAGELENGTH, height);
  TIFFSetField (t, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB);
  TIFFSetField (t, TIFFTAG_SAMPLESPERPIXEL, 3);
  TIFFSetField (t, TIFFTAG_BITSPERSAMPLE, 8);
  TIFFSetField (t, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
  for (int y = 0; y < height; ++y)
    {
      std::array<std::uint8_t, width * 3> row;
      for (int x = 0; x < width; ++x)
        std::fill_n (row.begin () + 3 * x, 3,
                     (x + y / 8) % 80 < 40 ? 40 : 220);
      check (TIFFWriteScanline (t, row.data (), y) >= 0);
    }
}
}

int
main ()
{
  cases::profile profile;
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.structure", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  catalog_store store (profile.database);
  edit_events events;
  work_queue workers;
  const auto path = profile.output / "stripes.tif";
  _stripes (path);
  const auto photo = import_source (store, events, path);
  constexpr instance_id flip{ 1 }, trim{ 2 }, exposure{ 3 }, target{ 4 },
      after{ 5 };
  auto doc = document_session::open (store, photo);
  auto edit = *doc.editor.current ();
  edit.stack = { { flip, flip_settings{ orientation::upright } },
                 { trim, crop_settings{} },
                 { exposure, exposure_settings{} },
                 { target, ashift_settings{ .rotation = 20 }, false },
                 { after, crop_settings{} } };
  doc.editor.apply (cases::valid (edit));
  check (doc.save (store, events));

  darkroom room (app, store, events, workers);
  check (room.open (photo));
  const auto ready = [&] { return !room.busy () && room.error ().empty (); };
  _wait (ready);
  check (room.panels ()->focus (target));
  auto *crop = room.panels ()->field (target, "cropmode");
  auto *grid = GTK_GRID (
      gtk_widget_get_next_sibling (gtk_widget_get_next_sibling (crop)));
  auto *detect = gtk_grid_get_child_at (grid, 3, 0);
  auto *fit = gtk_grid_get_child_at (grid, 1, 1);
  auto *message = gtk_widget_get_last_child (gtk_widget_get_parent (crop));
  const auto click
      = [] (GtkWidget *w) { g_signal_emit_by_name (w, "clicked"); };
  _wait ([&] { return ready () && gtk_widget_get_mapped (detect); });
  check (!gtk_widget_is_sensitive (fit));
  auto &editor = room.current ()->document.editor;

  click (detect);
  _wait (ready);
  check (editor.control (target)->enabled);
  check (gtk_widget_is_sensitive (fit) && !gtk_widget_get_visible (message));
  auto &actions = room.current ()->actions;
  const auto change = [&] (instance_id id, const operation_values &value)
    {
      check (actions.send (editor.id (), replace_settings{ id, value })
             == action_result::changed);
    };
  const auto rotation = [&]
    {
      return editor.control (target)->params.as<ashift_settings> ().rotation;
    };
  const double tilt = std::atan (.125) * 180 / G_PI;

  // exposure and a later crop keep the lines available for an immediate fit
  change (exposure, exposure_settings{ .ev = -.5 });
  change (after, crop_settings{ .right = .75 });
  _wait (ready);
  click (fit);
  check (std::abs (rotation () + tilt) < 1);
  _wait (ready);

  // mirroring reverses the slope, cropping preserves it
  change (flip, flip_settings{ orientation::horizontal });
  _wait (ready);
  click (fit);
  _wait (ready);
  check (std::abs (rotation () - tilt) < 1);
  change (target, ashift_settings{ .rotation = 20 });
  change (trim, crop_settings{ .bottom = .5 });
  _wait (ready);
  click (fit);
  _wait (ready);
  check (std::abs (rotation () - tilt) < 1);
  click (detect);
  check (!gtk_widget_is_sensitive (fit));
  auto *manual = gtk_widget_get_next_sibling (GTK_WIDGET (grid));
  check (GTK_IS_EXPANDER (manual));
  gtk_expander_set_expanded (GTK_EXPANDER (manual), true);
  _wait (
      [&]
        { return ready () && room.panels ()->field (target, "lensshift_v"); });
  const auto labels = [&] (const char *vertical, const char *horizontal)
    {
      gtk_test_accessible_assert_property (
          bauhaus::track (room.panels ()->field (target, "lensshift_v")),
          GTK_ACCESSIBLE_PROPERTY_LABEL, vertical);
      gtk_test_accessible_assert_property (
          bauhaus::track (room.panels ()->field (target, "lensshift_h")),
          GTK_ACCESSIBLE_PROPERTY_LABEL, horizontal);
    };
  labels ("lens shift (vertical)", "lens shift (horizontal)");
  change (target,
          ashift_settings{ .rotation = 90, .cropmode = ashift_crop::off });
  _wait (ready);
  labels ("lens shift (horizontal)", "lens shift (vertical)");
  check (actions.send (editor.id (), undo{}) == action_result::changed);
  _wait (ready);
  labels ("lens shift (vertical)", "lens shift (horizontal)");
  check (actions.send (editor.id (), undo{}) == action_result::changed);
  _wait (ready);
  auto before = editor.current ();

  enum class interrupt
  {
    toggle,
    geometry,
    proof,
    unbind
  };
  for (auto action : { interrupt::toggle, interrupt::geometry,
                       interrupt::proof, interrupt::unbind })
    {
      std::binary_semaphore entered (0), release (0);
      auto blocker = workers.submit (
          [&] (std::stop_token)
            {
              entered.release ();
              release.acquire ();
            });
      check (blocker.has_value ());
      entered.acquire ();
      click (detect);
      check (room.busy () && gtk_widget_get_visible (message));
      click (fit);
      switch (action)
        {
        case interrupt::toggle:
          click (detect);
          break;
        case interrupt::geometry:
          change (flip, flip_settings{ orientation::upright });
          before = editor.current ();
          break;
        case interrupt::proof:
          room.set_proof (bind_target (edit.output));
          break;
        case interrupt::unbind:
          room.set_panels (editor_panels ());
          break;
        }
      release.release ();
      blocker->get ();
      _wait (ready);
      check (editor.current () == before);
      if (action == interrupt::proof || action == interrupt::geometry)
        {
          check (!gtk_widget_get_visible (message));
          click (detect);
        }
    }
}
