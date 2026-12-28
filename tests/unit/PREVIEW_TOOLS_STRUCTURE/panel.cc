/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/ashift/settings.h"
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
  constexpr instance_id target{ 1 };
  auto doc = document_session::open (store, photo);
  auto edit = *doc.editor.current ();
  edit.stack = { { target, ashift_settings{ .rotation = 20 }, false } };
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
  check (editor.current ()->stack.front ().enabled);
  check (gtk_widget_is_sensitive (fit) && !gtk_widget_get_visible (message));
  click (fit);
  _wait (ready);
  // the vertical stripes lean one pixel for each eight rows at the input
  const auto rotation = editor.current ()
                            ->stack.front ()
                            .params.as<ashift_settings> ()
                            .rotation;
  check (std::abs (rotation + std::atan (.125) * 180 / G_PI) < 1);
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
  auto &actions = room.current ()->actions;
  check (actions.send (
             editor.id (),
             replace_settings{
                 target, ashift_settings{ .rotation = 90,
                                          .cropmode = ashift_crop::off } })
         == action_result::changed);
  _wait (ready);
  labels ("lens shift (horizontal)", "lens shift (vertical)");
  check (actions.send (editor.id (), undo{}) == action_result::changed);
  _wait (ready);
  labels ("lens shift (vertical)", "lens shift (horizontal)");
  check (actions.send (editor.id (), undo{}) == action_result::changed);
  _wait (ready);
  const auto before = editor.current ();

  enum class interrupt
  {
    toggle,
    proof,
    unbind
  };
  for (auto action :
       { interrupt::toggle, interrupt::proof, interrupt::unbind })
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
      if (action == interrupt::proof)
        {
          check (!gtk_widget_get_visible (message));
          click (detect);
        }
    }
}
