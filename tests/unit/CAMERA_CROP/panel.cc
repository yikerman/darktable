/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "fixture.h"
#include "ops/crop/settings.h"
#include "session/prepare_import.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/settings.hpp"
#include "ui/libs/modulegroups.hpp"

using namespace dt;
using cases::check;

int
main ()
{
  const cases::profile paths;
  gtk_init ();
  catalog_store store (paths.database);
  edit_events events;
  settings_store settings (paths.config / "crop.ini");
  for (bool user : { false, true })
    {
      const auto path = paths.output / (user ? "user.dng" : "camera.dng");
      const auto original
          = std::make_shared<decoded_image> (cases::framed_sensor (
              path,
              { { "Exif.Image.Make", "Canon" },
                { "Exif.Canon.AspectInfo", "7 80 45 0 10" },
                { "Exif.Image.DefaultUserCrop",
                  user ? "1/4 1/8 3/4 1/2" : "0/1 0/1 1/1 1/1" } },
              6));
      const auto version
          = import_photos (store, events, std::array{ prepare_import (path) })
                .front ();
      const auto facts = camera_exposure (original->facts);
      auto image
          = std::make_shared<bound_image> (store, version, events, facts);
      auto &editor = image->document.editor;
      const auto initial = editor.current ();
      const auto &crop = cases::step<crop_settings> (*initial);
      check (crop.enabled == !user);
      auto *window = gtk_window_new ();
      auto *host = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
      gtk_window_set_child (GTK_WINDOW (window), GTK_WIDGET (host));
      {
        settings.set_text ("plugins/darkroom/crop", "ratio_d", "13");
        settings.set_text ("plugins/darkroom/crop", "ratio_n", "7");
        panel_stack panels (host, store, image, events, facts, 0,
                            editor_panels (), {}, {}, {}, original, {},
                            { .preferences = &settings });
        gtk_window_present (GTK_WINDOW (window));
        check (panels.initial ("crop") == crop.params
               && panels.focus (crop.id));
        auto *chooser = panels.control (crop.id);
        const auto shown = [&]
          {
            auto *item
                = gtk_drop_down_get_selected_item (GTK_DROP_DOWN (chooser));
            return std::string_view (
                gtk_string_object_get_string (GTK_STRING_OBJECT (item)));
          };
        const auto label = user ? "freehand" : "16:9, HDTV  1.78";
        check (shown () == label && editor.current () == initial);
        check (bauhaus::choose_text (chooser, "1:1"));
        check (shown () == "square  1.00"
               && cases::step<crop_settings> (*editor.current ()).enabled);
        check (panels.reset (crop.id));
        const auto &reset = cases::step<crop_settings> (*editor.current ());
        check (reset.enabled && reset.params == crop.params
               && shown () == label);
        check (settings.text ("plugins/darkroom/crop", "ratio_d") == "0"
               && settings.text ("plugins/darkroom/crop", "ratio_n") == "0");
        for (int i = 0; i < 2; ++i)
          check (image->actions.send (editor.id (), undo{})
                 == action_result::changed);
        check (editor.current () == initial);
      }
      gtk_window_destroy (GTK_WINDOW (window));
    }
}
