/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/colorbalance/settings.h"
#include "ops/profile_gamma/settings.h"
#include "tests/unit/COLOR_BOUNDARY/check.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include "ui/views/darkroom.hpp"

#include <bit>
#include <cmath>
#include <fstream>

using namespace dt;
using cases::check;

static void
_edge (const std::filesystem::path &path)
{
  std::ofstream file (path, std::ios::binary);
  file << "Pf\n32 32\n"
       << (std::endian::native == std::endian::little ? -1 : 1) << ".0\n";
  for (int y = 0; y < 32; ++y)
    for (int x = 0; x < 32; ++x)
      {
        const auto sample
            = std::bit_cast<std::array<char, 4>> (x < 16 ? 1.f / 256 : 1.f);
        file.write (sample.data (), sample.size ());
      }
  check (file.good ());
}

static void
_pick (GtkApplication *app, const cases::profile &paths)
{
  catalog_store store (paths.database);
  edit_events events;
  work_queue workers;
  const auto file = paths.output / "edge.pfm";
  _edge (file);
  const auto version = import_source (store, events, file);
  constexpr instance_id profile{ 2 }, balance{ 3 };
  const ops::colorbalance_settings grade{ .lift = { 1, 2, .07f, 2 } };
  {
    auto doc = document_session::open (store, version);
    auto root = *doc.editor.current ();
    root.working = DT_COLORSPACE_LIN_REC709;
    root.stack = { { instance_id{ 1 }, exposure_settings{ -1 } },
                   { profile, ops::profile_gamma_settings{}, false },
                   { balance, grade, false } };
    doc.editor.apply (cases::valid (root));
    check (doc.save (store, events));
  }

  darkroom room (app, store, events, workers);
  const auto finish = [&]
    {
      while (room.busy ())
        g_main_context_iteration (nullptr, true);
      if (!room.error ().empty ())
        g_error ("%s", room.error ().c_str ());
    };
  const auto open = [&]
    {
      check (room.open (version));
      finish ();
      check (room.panels ()->focus (profile));
      gtk_test_widget_wait_for_draw (room.canvas ());
      finish ();
    };
  const auto field
      = [&] (const char *key) { return room.panels ()->field (profile, key); };
  const auto shown = [&] (const char *key)
    { return gtk_spin_button_get_value (bauhaus::entry (field (key))); };
  // the initial 2% to 98% selection covers [0,31) on each axis
  constexpr double gray = (16. / 256 + 15) / 31 / 2;
  const double black = std::log2 (1. / 512 / gray);
  const auto verify = [&]
    {
      const auto &step = present (find_instance (
          *room.current ()->document.editor.current (), profile));
      const auto p = step.params.as<ops::profile_gamma_settings> ();
      check (step.enabled);
      cases::close (p.grey_point, 100 * gray, 1e-5);
      cases::close (p.shadows_range, black, 1e-5);
      cases::close (p.dynamic_range, 8, 1e-5);
      check (shown ("grey_point") == p.grey_point
             && shown ("shadows_range") == p.shadows_range
             && shown ("dynamic_range") == p.dynamic_range);
    };
  open ();
  const auto first = room.current ();
  auto &editor = first->document.editor;
  const auto original = editor.current ();
  for (const auto zoom : { .5, 1. })
    {
      set_magnification (room.canvas (), { zoom_mode::fixed, zoom });
      finish ();
      room.observe ({ { measurement_kind::picker,
                        measurement_space::working,
                        { 0, 0, 16, 16 } },
                      { measurement_kind::picker,
                        measurement_space::working,
                        { 1, 1, 1, 1 } },
                      { measurement_kind::picker,
                        measurement_space::input_rgb,
                        { 0, 0, 31, 31 },
                        profile,
                        true } });
      finish ();
      const auto reading = [&] (int i)
        {
          return std::get<picker_values> (
              room.view ()->accepted ()->frame->observations.at (i).values);
        };
      check (room.view ()->accepted ()->request->options.grid.scale == zoom);
      const auto native = reading (2);
      cases::close (native.mean[0], gray, 1e-6);
      cases::close (native.minimum[0], 1. / 512, 1e-6);
      cases::close (native.maximum[0], .5, 1e-6);
      const auto minimum = reading (0).minimum[0];
      if (zoom < 1)
        check (minimum < 0);
      else
        cases::close (minimum, 1. / 512, 1e-6);
      auto *tune = gtk_widget_get_next_sibling (field ("security_factor"));
      auto *button = gtk_widget_get_last_child (tune);
      check (gtk_widget_get_mapped (button));
      g_signal_emit_by_name (button, "clicked");
      finish ();
      verify ();
      cases::close (reading (1).mean[0], 0x1p-16, 1e-6);
      check (room.key (GDK_KEY_Escape, {}));
      const auto adjusted = editor.current ();
      room.history (false);
      finish ();
      check (editor.current () == original && shown ("grey_point") == 18);
      cases::close (reading (1).mean[0], 1. / 512, 1e-6);
      if (zoom == 1)
        {
          room.history (true);
          finish ();
          check (editor.current () == adjusted);
          verify ();
          cases::close (reading (1).mean[0], 0x1p-16, 1e-6);
        }
    }
  const auto saved = editor.current ();
  check (room.save ());
  finish ();
  open ();
  check (room.current () != first
         && *room.current ()->document.editor.current () == *saved);
  verify ();
  room.observe ({ { measurement_kind::picker,
                    measurement_space::working,
                    { 1, 1, 1, 1 } } });
  finish ();
  const auto &reopened = room.view ()->accepted ()->frame->observations.at (0);
  cases::close (std::get<picker_values> (reopened.values).mean[0], 0x1p-16,
                1e-6);
  check (room.panels ()->focus (balance));
  auto *hue = gtk_widget_get_next_sibling (
      room.panels ()->field (balance, "lift_factor"));
  auto *sat = bauhaus::entry (gtk_widget_get_next_sibling (hue));
  cases::close (gtk_spin_button_get_value (sat), 100, 1e-6);
  check (room.current ()->document.editor.current ()->stack.back ().params
         == grade);
}

int
main ()
{
  cases::profile paths;
  auto *app = gtk_application_new ("org.darktable.test.values",
                                   G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  _pick (app, paths);
  g_object_unref (app);
}
