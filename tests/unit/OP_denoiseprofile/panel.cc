/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/denoiseprofile/panel.hpp"
#include "ops/denoiseprofile/settings.h"
#include "tests/unit/COLOR_BOUNDARY/check.h"
#include "tests/unit/support/profile.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/settings.hpp"
#include "ui/panels/operation_gui.hpp"

#include <fstream>

using namespace dt;
using namespace dt::ops;
using cases::check;
using s = denoiseprofile_settings;

int
main ()
{
  cases::profile paths;
  gtk_init ();
  catalog_store store (paths.database);
  edit_events events;
  const auto path = paths.output / "photo";
  std::ofstream (path) << "photo";
  const auto version = import_source (store, events, path);
  auto doc = document_session::open (store, version);
  auto &editor = doc.editor;
  edit_actions actions (editor, events);
  const instance_id id{ 8 };
  const auto send = [&] (edit_command command)
    { return actions.send (editor.id (), std::move (command)); };
  settings_store preferences (paths.config / "settings");
  input_facts facts{};
  facts.make = "Canon";
  facts.model = "EOS-1Ds";
  facts.highlight_bias = 1.5f;
  facts.iso = 200;
  const auto initial = denoiseprofile_defaults (facts);
  check (send (add_instance{ { id, initial } }) == action_result::changed);
  auto pixels = image_buffer::allocate (
      { 0, 0, 8, 8 }, { color_model::rgb, channel_role::alpha });
  auto *host = GTK_WINDOW (gtk_window_new ());
  const auto values = [&]
    {
      return present (find_instance (*editor.current (), id)).params.as<s> ();
    };
  for (bool advanced : { false, true })
    {
      if (advanced)
        {
          preferences.override ("plugins/darkroom/denoiseprofile/"
                                "show_compute_variance_mode=true");
          facts.iso = 300;
        }
      auto original
          = std::make_shared<decoded_image> (source_id{}, facts, pixels);
      panel_context context{ .editor = editor,
                             .actions = actions,
                             .events = events,
                             .facts = {},
                             .original = original,
                             .preferences = &preferences };
      auto panel = denoiseprofile_panel (context, id);
      gtk_window_set_child (host, panel.widget);
      gtk_window_present (host);
      auto changes = events.subscribe (
          [&] (const edit_event &event)
            {
              if (const auto *change = std::get_if<live_edit> (&event))
                if (const auto *item = find_instance (*change->root, id))
                  panel.refresh (*item);
            });
      auto *profile = GTK_DROP_DOWN (panel.primary);
      auto *compensate = gtk_widget_get_next_sibling (panel.primary);
      auto *wb = gtk_widget_get_next_sibling (compensate);
      auto *mode = GTK_DROP_DOWN (gtk_widget_get_next_sibling (wb));
      auto *color = field_control (panel, "wavelet_color_mode");
      auto *rgb = gtk_widget_get_next_sibling (color);
      auto *yuv = gtk_widget_get_next_sibling (rgb);
      auto *graph = gtk_widget_get_next_sibling (yuv);
      auto *labels = GTK_STRING_LIST (gtk_drop_down_get_model (profile));
      const auto name = [&]
        { return std::string_view (gtk_string_list_get_string (labels, 0)); };
      check (g_list_model_get_n_items (G_LIST_MODEL (labels)) == 14);
      check (name ()
             == (advanced ? "interpolated ISO 150 (ISO 300 -1 EV)"
                          : "found ISO 100 (ISO 200 -1 EV)"));
      check (g_list_model_get_n_items (gtk_drop_down_get_model (mode))
             == (advanced ? 5u : 4u));
      check (gtk_widget_get_visible (compensate));
      check (gtk_widget_get_visible (yuv) && !gtk_widget_get_visible (rgb));
      check (gtk_widget_get_focusable (graph));
      gtk_test_accessible_assert_property (GTK_ACCESSIBLE (graph),
                                           GTK_ACCESSIBLE_PROPERTY_LABEL,
                                           "denoise (profiled) graph");
      gtk_test_widget_wait_for_draw (graph);
      gtk_check_button_set_active (GTK_CHECK_BUTTON (compensate), false);
      check (!values ().compensate_hilite_pres);
      check (name () == (advanced ? "interpolated ISO 300" : "found ISO 200"));
      send (undo{});
      check (values ().compensate_hilite_pres);
      gtk_drop_down_set_selected (profile, 2);
      const auto manual = values ();
      check (manual.profile == noise_profiles (facts)[1].noise);
      gtk_check_button_set_active (GTK_CHECK_BUTTON (wb), false);
      check (!values ().wb_adaptive_anscombe);
      send (undo{});
      check (values () == manual);
      gtk_drop_down_set_selected (GTK_DROP_DOWN (color), 0);
      check (gtk_widget_get_visible (rgb) && !gtk_widget_get_visible (yuv));
      gtk_notebook_set_current_page (GTK_NOTEBOOK (rgb), 2);
      panel.reset ();
      check (gtk_notebook_get_current_page (GTK_NOTEBOOK (rgb)) == 0);
      for (int index = 0; index < (advanced ? 5 : 4); ++index)
        {
          gtk_drop_down_set_selected (mode, index);
          const auto applied = values ();
          check (int (applied.mode) == index);
          check (bool (gtk_widget_get_visible (graph)) == applied.wavelets ());
          check (
              bool (gtk_widget_get_visible (field_control (panel, "radius")))
              == (index == 0));
          check (bool (gtk_widget_get_visible (
                     field_control (panel, "overshooting")))
                 == applied.automatic ());
          check (bool (gtk_widget_get_visible (field_control (panel, "bias")))
                 != applied.automatic ());
          check (bool (doc.save (store, events)));
          check (*document_session::open (store, version).editor.current ()
                 == *editor.current ());
          send (undo{});
          check (values () != applied);
          send (redo{});
          check (values () == applied);
        }
      if (advanced)
        {
          auto *variance = gtk_widget_get_last_child (panel.widget);
          check (gtk_widget_get_visible (variance));
          auto *value = GTK_LABEL (gtk_widget_get_last_child (
              gtk_widget_get_last_child (variance)));
          denoiseprofile_reading (panel.widget, std::array{ .25f, .5f, .75f });
          check (std::string_view (gtk_label_get_text (value)) == "0.75");
          denoiseprofile_reading (panel.widget, {});
          check (std::string_view (gtk_label_get_text (value)).empty ());
        }
      send (replace_settings{
          id, preset (s::name, operation (s::name).presets.front ()) });
      check (values ().bands[4] == denoise_bands{}
             && values ().strength == 1.2f);
      send (replace_settings{ id, initial });
      check (gtk_drop_down_get_selected (profile) == 0);
      changes.reset ();
      panel.unbind ();
      gtk_drop_down_set_selected (profile, 1);
      gtk_drop_down_set_selected (mode, 0);
      gtk_check_button_set_active (GTK_CHECK_BUTTON (wb), false);
      denoiseprofile_reading (panel.widget, std::array{ 1.f, 2.f, 3.f });
      check (values () == initial);
      gtk_window_set_child (host, nullptr);
    }
  gtk_window_destroy (host);
}
