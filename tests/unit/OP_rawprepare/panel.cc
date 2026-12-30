/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/rawprepare/settings.h"
#include "tests/unit/OP_crop/labels.h"
#include "tests/unit/RAW_INPUT_CONTROLS/fixture.h"
#include "tests/unit/RAW_LAYOUT/fixtures.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/desktop/theme.h"
#include "ui/gui/workspace.hpp"
#include "ui/views/darkroom.hpp"

#include <source_location>

using namespace dt;
using ops::raw_levels;

static void
_check (bool value, std::source_location at = std::source_location::current ())
{
  if (!value)
    g_error ("failed line %u", at.line ());
}

static void
_wait (auto ready, std::source_location at = std::source_location::current ())
{
  const auto deadline = g_get_monotonic_time () + 6 * G_TIME_SPAN_SECOND;
  while (!ready () && g_get_monotonic_time () < deadline)
    {
      while (g_main_context_iteration (nullptr, false))
        {
        }
      g_usleep (1000);
    }
  _check (ready (), at);
}

static void
_set (GtkWidget *slider, double value)
{
  gtk_spin_button_set_value (bauhaus::entry (slider), value);
}

static double
_get (GtkWidget *slider)
{
  return gtk_spin_button_get_value (bauhaus::entry (slider));
}

int
main ()
{
  cases::profile paths;
  g_log_set_writer_func (cases::popup_log, nullptr, nullptr);
  auto *app = gtk_application_new ("org.darktable.test.rawprepare",
                                   G_APPLICATION_NON_UNIQUE);
  _check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  _check (apply_theme (gdk_display_get_default (),
                       { .colors = palette::dark, .icons = true })
              .empty ());
  const auto raw = paths.home / "matrixless.dng";
  const auto mono = paths.home / "monochrome.dng";
  cases::write_sensor (raw, { input_kind::bayer, 16, false, 6 },
                       cases::sensor_signal,
                       [] (TIFF *t)
                         {
                           cases::flat_field (t, { 0 });
                           TIFFUnsetField (t, TIFFTAG_COLORMATRIX1);
                           const float neutral[]{ .5f, 1, .25f };
                           TIFFSetField (t, TIFFTAG_ASSHOTNEUTRAL, 3, neutral);
                         });
  cases::write_sensor (mono, { input_kind::monochrome });
  catalog_store store (paths.database);
  edit_events events;
  work_queue workers (2);
  const auto raw_version = import_source (store, events, raw);
  const auto mono_version = import_source (store, events, mono);
  auto *host = open_window (app, "raw black/white point");
  const auto load = [&] (darkroom &room, auto version)
    {
      _check (room.open (version));
      _wait ([&] { return !room.busy (); });
      _check (room.error ().empty ());
      const auto &item = room.current ()->document.editor.current ()->stack[0];
      _check (room.panels ()->focus (item.id)
              && room.panels ()->focused () == item.id);
      return item.id;
    };
  const auto authored = raw_levels{ { 101, 202, 303, 404 }, 4000 };
  const auto override = std::array{ 3.5f, 1.f, 4.f, 1.f };
  const auto initial = std::array{ 2.f, 1.f, 4.f, 1.f };
  const rawprepare_settings edited{ override, authored, {}, true };
  const rawprepare_settings passthrough{ override, raw_levels{},
                                         std::array{ 0, 0, 0, 0 } };
  {
    darkroom room (app, store, events, workers, host);
    const auto id = load (room, raw_version);
    const auto current = [&]
      {
        return room.current ()
            ->document.editor.current ()
            ->stack[0]
            .params.as<rawprepare_settings> ();
      };
    const auto preview = [&]
      {
        _wait ([&] { return !room.busy (); });
        const auto shown = room.view ()->accepted ();
        _check (room.error ().empty () && shown
                && shown->request->closure.root
                       == room.current ()->document.editor.current ());
        return shown->frame->pixels;
      };
    auto *first = room.panels ()->control (id);
    auto *flat = GTK_DROP_DOWN (room.panels ()->field (id, "flat_field"));
    _check (first && current ().reference_gains == initial
            && !current ().levels && gtk_drop_down_get_selected (flat) == 1);
    gtk_test_accessible_assert_property (bauhaus::track (first),
                                         GTK_ACCESSIBLE_PROPERTY_LABEL,
                                         "black level 0");
    constexpr std::array metadata{ 256.f, 192.f, 128.f, 64.f };
    auto *white = first;
    for (int i = 0; i < 4; ++i)
      {
        _check (_get (white) == metadata[i]);
        _set (white, authored.black[i]);
        white = gtk_widget_get_next_sibling (white);
      }
    auto *warning = gtk_widget_get_next_sibling (white);
    auto *red = gtk_widget_get_next_sibling (warning);
    _check (_get (white) == 4160 && _get (red) == 2);
    _set (white, 90);
    _check (gtk_widget_get_visible (warning));
    _set (white, authored.white);
    _check (!gtk_widget_get_visible (warning));
    _set (red, override[0]);
    _check (current () == edited);
    room.history (false);
    _check (_get (red) == 2 && current ().reference_gains == initial);
    room.history (true);
    _check (current ().reference_gains == override);
    const auto cropped = preview ();
    _check (room.processed_bounds (raw_version) == pixel_rect{ 0, 0, 81, 87 });
    auto *menu = room.panels ()->menu (id);
    _check (menu);
    _wait ([&] { return !room.panels ()->loading_recipe (); });
    auto *model = gtk_popover_menu_get_menu_model (GTK_POPOVER_MENU (menu));
    g_autofree char *label = nullptr;
    _check (g_menu_model_get_item_attribute (model, 1, G_MENU_ATTRIBUTE_LABEL,
                                             "s", &label)
            && std::string_view (label) == "passthrough");
    _check (gtk_widget_activate_action (GTK_WIDGET (menu), "prompt.activate",
                                        "u", 1u));
    _check (current () == passthrough
            && gtk_drop_down_get_selected (flat) == 0);
    _check (_get (first) == 0 && _get (white) == 65535 && _get (red) == 3.5);
    const auto full = preview ();
    _check (room.processed_bounds (raw_version) == pixel_rect{ 0, 0, 83, 91 });
    room.history (false);
    _check (current () == edited && gtk_drop_down_get_selected (flat) == 1
            && cases::same (cropped, preview (), 1e-6f));
    _check (room.panels ()->reset (id));
    _check (current () == rawprepare_settings{ initial, {}, {}, true });
    room.history (false);
    _check (current () == edited);
    _check (room.save ());

    g_object_ref (first);
    const auto mono_id = load (room, mono_version);
    auto *black = room.panels ()->control (mono_id);
    _check (_get (black) == 160);
    auto *mono_white = gtk_widget_get_next_sibling (black);
    _check (_get (mono_white) == 4160);
    _set (black, 177);
    const auto coupled = raw_levels{ { 177, 177, 177, 177 }, 4160 };
    _check (current ().levels == coupled && !current ().reference_gains);
    _set (first, 256);
    g_object_unref (first);
    _check (current ().levels == coupled);
    room.history (false);
    _check (!current ().levels && _get (black) == 160);
    room.history (true);
    _check (current ().levels == coupled && room.save ());

    const auto reopened_id = load (room, raw_version);
    _check (reopened_id == id && current () == edited
            && cases::same (cropped, preview (), 1e-6f));
    auto *widget = room.panels ()->control (id);
    for (float value : authored.black)
      {
        _check (_get (widget) == value);
        widget = gtk_widget_get_next_sibling (widget);
      }
    _check (_get (widget) == authored.white);
    menu = room.panels ()->menu (id);
    _wait ([&] { return !room.panels ()->loading_recipe (); });
    _check (gtk_widget_activate_action (GTK_WIDGET (menu), "prompt.activate",
                                        "u", 1u));
    _check (current () == passthrough && room.save ());
    load (room, mono_version);
    _check (current ().levels == coupled
            && _get (room.panels ()->control (mono_id)) == 177);
    load (room, raw_version);
    _check (current () == passthrough
            && cases::same (full, preview (), 1e-6f));
  }
  gtk_window_destroy (host);
  workers.drain ();
  g_object_unref (app);
}
