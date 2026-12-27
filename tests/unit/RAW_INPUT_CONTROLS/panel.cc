/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/input.h"
#include "fixture.h"
#include "ops/rawprepare/settings.h"
#include "session/prepare_import.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/settings.hpp"
#include "ui/libs/modulegroups.hpp"

#include <source_location>

using namespace dt;

static void
_check (bool ok, std::source_location at = std::source_location::current ())
{
  if (!ok)
    g_error ("RAW controls failed at %u", at.line ());
}

int
main ()
{
  const cases::profile paths;
  gtk_init ();
  catalog_store store (paths.database);
  edit_events events;
  settings_store preferences (paths.config / "preferences");
  for (int fixture : { 0, 1, 2 })
    {
      const auto path = paths.output / (std::to_string (fixture) + ".dng");
      const bool linear = fixture == 2, floating = fixture == 1;
      if (linear)
        cases::write_linear (path);
      else
        cases::write_sensor (
            path, { input_kind::bayer, floating ? 32 : 16, floating },
            cases::sensor_signal,
            [] (TIFF *t) { cases::flat_field (t, { 0 }); });
      const auto original = std::make_shared<decoded_image> (
          decode_source (present (pinned_source::read (path))));
      const auto facts = camera_exposure (original->facts);
      const auto versions
          = import_photos (store, events, std::array{ prepare_import (path) });
      auto image = std::make_shared<bound_image> (store, versions.front (),
                                                  events, facts);
      auto &editor = image->document.editor;
      const auto exposure
          = cases::step<exposure_settings> (*editor.current ()).id;
      const auto id = editor.current ()->stack.front ().id;
      const auto read = [&]
        {
          return editor.current ()
              ->stack.front ()
              .params.as<rawprepare_settings> ();
        };
      for (bool enabled : { false, true })
        {
          preferences.set (allow_editing_crop, enabled);
          auto *window = gtk_window_new ();
          auto *host = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
          gtk_window_set_child (GTK_WINDOW (window), GTK_WIDGET (host));
          {
            panel_stack panels (host, store, image, events, facts, 0,
                                editor_panels (), {}, {}, {}, original, {},
                                { .preferences = &preferences });
            gtk_window_present (GTK_WINDOW (window));
            _check (panels.focus (id));
            auto *first = panels.control (id);
            auto *flat = panels.field (id, "flat_field");
            _check (flat && first && read ().flat_field == !linear);
            auto *crop = gtk_widget_get_next_sibling (flat);
            _check (bool (crop) == enabled);
            if (enabled)
              {
                auto *left = gtk_widget_get_next_sibling (crop);
                gtk_spin_button_set_value (bauhaus::entry (left), 7);
                _check (read ().borders == std::array{ 7, 1, 1, 1 });
                _check (image->actions.send (editor.id (), undo{})
                        == action_result::changed);
                _check (!read ().borders
                        && gtk_spin_button_get_value (bauhaus::entry (left))
                               == 3);
                gtk_drop_down_set_selected (GTK_DROP_DOWN (flat),
                                            linear ? 1 : 0);
                _check (read ().flat_field == linear);
                if (linear)
                  {
                    gtk_spin_button_set_value (bauhaus::entry (first), 100);
                    _check (read ().levels->black
                            == std::array{ 100.f, 128.f, 192.f, 140.f });
                  }
                _check (panels.reset (id));
                _check (!read ().levels && read ().flat_field == !linear);
              }
            _check (panels.focus (exposure));
            const bool eligible = !linear && !floating;
            _check (bool (gtk_widget_get_sensitive (
                        panels.field (exposure, "deflicker")))
                    == eligible);
            if (enabled)
              {
                _check ((image->actions.send (
                             editor.id (),
                             set_exposure{ exposure, exposure_field::deflicker,
                                           1 })
                         == action_result::changed)
                        == eligible);
                if (!eligible)
                  _check (image->actions.send (
                              editor.id (),
                              replace_settings{
                                  exposure,
                                  exposure_settings{ .deflicker = true } })
                          == action_result::rejected);
              }
          }
          gtk_window_destroy (GTK_WINDOW (window));
        }
    }
}
