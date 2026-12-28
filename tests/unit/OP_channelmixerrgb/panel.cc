/*
    This file is part of darktable,
    Copyright (C) 2020-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/channelmixerrgb/panel.hpp"
#include "codecs/input.h"
#include "core/work_queue.h"
#include "ops/channelmixerrgb/presets.h"
#include "runtime/analysis.h"
#include "session/prepare_import.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/RECIPES/menu.h"
#include "tests/unit/support/profile.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/settings.hpp"
#include "ui/libs/modulegroups.hpp"

#include <cmath>
#include <source_location>

using namespace dt;
using namespace dt::ops::calibration;
using s = channelmixerrgb_settings;

static void
_check (bool ok, std::source_location at = std::source_location::current ())
{
  if (!ok)
    g_error ("color calibration panel failed at %u", at.line ());
}

static GtkWidget *
_find (GtkWidget *w, std::string_view text)
{
  if (GTK_IS_LABEL (w) && gtk_label_get_text (GTK_LABEL (w)) == text)
    return w;
  for (auto *child = gtk_widget_get_first_child (w); child;
       child = gtk_widget_get_next_sibling (child))
    if (auto *result = _find (child, text))
      return result;
  return nullptr;
}

int
main ()
{
  const cases::profile paths;
  gtk_init ();
  settings_store prefs (paths.config / "prefs");
  catalog_store store (paths.database);
  edit_events events;
  work_queue workers (1);
  const auto lights = camera_presets ("Canon", "PowerShot A630");
  _check (!lights.empty () && lights.front ().name == "Daylight");
  const auto neutral = lights.front ().at (0);
  _check (std::abs (neutral[0] * 1.831422 - 1) < 1e-6 && neutral[1] == 1
          && std::abs (neutral[2] * 1.245671 - 1) < 1e-6);
  auto *window = gtk_window_new ();
  auto *host = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  gtk_window_set_child (GTK_WINDOW (window), GTK_WIDGET (host));
  for (bool raw : { false, true })
    {
      const auto path = paths.output / (raw ? "chart.dng" : "chart.tif");
      if (raw)
        cases::write_bayer (path);
      else
        cases::write_chart (path);
      const auto decoded = std::make_shared<decoded_image> (
          decode_source (pinned_source::read (path).value ()));
      if (raw)
        {
          decoded->facts.make = "Canon";
          decoded->facts.model = "PowerShot A630";
        }
      const auto versions
          = import_photos (store, events, std::array{ prepare_import (path) });
      const auto facts = camera_exposure (decoded->facts);
      const auto image = std::make_shared<bound_image> (
          store, versions.front (), events, facts);
      auto &editor = image->document.editor;
      const instance_id id{ 42 };
      _check (image->actions.send (editor.id (),
                                   add_default{ { id, defaults (s::name) } })
              == action_result::changed);
      const auto read = [&]
        { return find_instance (*editor.current (), id)->params.as<s> (); };
      const auto undo_one = [&]
        {
          _check (image->actions.send (editor.id (), undo{})
                  == action_result::changed);
        };
      const auto save = [&]
        {
          _check (image->document.save (store, events));
          const auto reopened
              = document_session::open (store, versions.front ());
          _check (*reopened.editor.current () == *editor.current ());
        };
      sample_receiver receive;
      GtkWidget *stale = nullptr;
      {
        panel_stack panels (
            host, store, image, events, facts, 0, editor_panels (), {}, {},
            [&] (picker_control control, prepare_sample prepare)
              {
                _check (control.id == id
                        && control.space == measurement_space::working);
                receive = prepare ();
              },
            decoded, {}, { .preferences = &prefs }, &workers);
        gtk_window_present (GTK_WINDOW (window));
        _check (panels.focus (id));
        auto field = [&] (const char *key)
          {
            auto *w = panels.field (id, key);
            _check (w != nullptr);
            return w;
          };
        auto number = [&] (const char *key, double v)
          { gtk_spin_button_set_value (bauhaus::entry (field (key)), v); };
        _check (read () == s{});
        auto *root = field ("adaptation");
        while (root && !gtk::attached<checker_host> (root))
          root = gtk_widget_get_parent (root);
        _check (root && _find (root, "CCT: 5003 K (daylight)"));
        if (raw)
          _check (_find (
              root,
              "more than one instance is adapting the scene illuminant"));
        if (raw)
          {
            auto *expander = GTK_EXPANDER (field ("camera_presets"));
            gtk_expander_set_expanded (expander, true);
            const auto deadline
                = g_get_monotonic_time () + 5 * G_TIME_SPAN_SECOND;
            while (!gtk_expander_get_child (expander)
                   && g_get_monotonic_time () < deadline)
              {
                g_main_context_iteration (nullptr, false);
                g_usleep (1000);
              }
            auto *list = gtk_expander_get_child (expander);
            _check (list);
            gtk_drop_down_set_selected (
                GTK_DROP_DOWN (gtk_widget_get_first_child (list)), 1);
            const auto light = read ();
            const float sum = neutral[0] + 1 + neutral[2];
            _check (light.illuminant == scene_illuminant::custom
                    && std::abs (light.x - neutral[0] / sum) < 1e-5
                    && std::abs (light.y - 1 / sum) < 1e-5);
            save ();
            undo_one ();
            _check (read () == s{});
            gtk_expander_set_expanded (expander, false);
          }
        auto *source = GTK_DROP_DOWN (field ("illuminant"));
        gtk_drop_down_set_selected (source, int (scene_illuminant::manual));
        _check (gtk_widget_get_visible (field ("hue"))
                && !gtk_widget_get_visible (field ("temperature")));
        number ("hue", 79.8);
        const auto hue = read ();
        _check (std::abs (hue.x - .36440703f) < 1e-5
                && std::abs (hue.y - .38434836f) < 1e-5);
        number ("chroma", 40.3);
        _check (read () != hue && _find (root, "CCT: 4048 K (invalid)"));
        undo_one ();
        _check (read () == hue && _find (root, "CCT: 4485 K (invalid)"));
        save ();
        auto *menu = panels.menu (id);
        _check (
            menu
            && cases::activate_preset (menu, "monochrome | luminance-based"));
        _check (read ().gray == triple{ 0, 1, 0 } && read ().normalize_gray);
        save ();
        undo_one ();
        _check (read () == hue);
        number ("red_g", .51);
        _check (read ().red[1] == .51f);
        undo_one ();
        _check (read () == hue);
        gtk_drop_down_set_selected (GTK_DROP_DOWN (field ("adaptation")), 4);
        _check (!gtk_widget_get_visible (GTK_WIDGET (source)));
        undo_one ();
        auto *button = field ("picker");
        g_signal_emit_by_name (button, "clicked");
        _check (bool (receive));
        receive ({ { { .5f, .4f, .3f }, {}, {} } });
        _check (read ().illuminant == scene_illuminant::manual
                && read () != hue);
        undo_one ();
        _check (read () == hue);
        auto *spot
            = GTK_EXPANDER (gtk_widget_get_next_sibling (field ("clip")));
        auto *mode = GTK_DROP_DOWN (
            gtk_widget_get_first_child (gtk_expander_get_child (spot)));
        gtk_drop_down_set_selected (mode, 1);
        g_signal_emit_by_name (button, "clicked");
        const auto previous = editor.current ();
        receive ({ { { .25f, .5f, .75f }, {}, {} } });
        _check (editor.current () == previous);
        gtk_drop_down_set_selected (mode, 0);
        auto *chart_box = GTK_EXPANDER (gtk_widget_get_last_child (root));
        gtk_expander_set_expanded (chart_box, true);
        bool sampled = false;
        gtk::attached<checker_host> (root)->request
            = [&] (const checker_request &request, auto receiver)
          {
            sampled = true;
            checker_reading data{ request, {}, editor.current ()->working };
            const auto convert
                = matrix_of (working_profile (data.working).from_xyz);
            for (const auto &patch : chart (request.chart).patches)
              {
                cmsCIEXYZ xyz;
                cmsLab2XYZ (nullptr, &xyz, &patch.reference);
                const auto rgb
                    = applied (convert, { { xyz.X, xyz.Y, xyz.Z } });
                data.sums.push_back ({ float (rgb.n[0]), float (rgb.n[1]),
                                       float (rgb.n[2]), 1 });
              }
            receiver (data);
          };
        const auto activate = [&] (const char *name)
          {
            auto *label = _find (root, name);
            _check (label != nullptr);
            g_signal_emit_by_name (gtk_widget_get_parent (label), "clicked");
          };
        activate ("validate");
        _check (sampled && read () == hue);
        activate ("recompute");
        activate ("accept");
        _check (read () != hue && convex (read ().checker_box));
        undo_one ();
        _check (read () == hue);
        _check (panels.reset (id));
        _check (!gtk_expander_get_expanded (chart_box));
        _check (read ().illuminant
                == (raw ? scene_illuminant::pipeline
                        : scene_illuminant::daylight));
        save ();
        undo_one ();
        _check (read () == hue);
        g_signal_emit_by_name (button, "clicked");
        stale = GTK_WIDGET (g_object_ref (source));
      }
      const auto kept = editor.current ();
      receive ({ { { 1, 1, 1 }, {}, {} } });
      gtk_drop_down_set_selected (GTK_DROP_DOWN (stale), 0);
      _check (editor.current () == kept);
      g_object_unref (stale);
    }
  gtk_window_destroy (GTK_WINDOW (window));
}
