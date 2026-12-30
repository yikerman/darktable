/*
    This file is part of darktable,
    Copyright (C) 2020-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/channelmixerrgb/panel.hpp"
#include "codecs/input.h"
#include "core/work_queue.h"
#include "ops/channelmixerrgb/presets.h"
#include "ops/exposure/settings.h"
#include "runtime/analysis.h"
#include "session/prepare_import.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/RECIPES/menu.h"
#include "tests/unit/support/gtk_x11.h"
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
  g_log_set_writer_func (cases::popup_log, nullptr, nullptr);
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
  gtk_window_set_title (GTK_WINDOW (window), "dt-calibration");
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
      if (!raw)
        _check (
            image->actions.send (
                editor.id (),
                add_instance{
                    { { 43 }, exposure_settings{ .ev = 1, .black = .125f } },
                    id })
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
      std::function<void (std::optional<triple>)> illuminate;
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
        auto &checker = *gtk::attached<checker_host> (root);
        illuminate = checker.illuminant;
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
        auto *tabs = GTK_NOTEBOOK (
            gtk_widget_get_ancestor (field ("red_g"), GTK_TYPE_NOTEBOOK));
        gtk_notebook_set_current_page (tabs, 1);
        auto *track = bauhaus::track (field ("red_g"));
        _check (gtk_widget_grab_focus (track));
        gtk_test_widget_wait_for_draw (track);
        int status;
        _check (g_spawn_command_line_sync (
                    "xdotool search --onlyvisible --name ^dt-calibration$ "
                    "windowfocus --sync key Home",
                    nullptr, nullptr, &status, nullptr)
                && !status);
        const auto limit = g_get_monotonic_time () + 3 * G_TIME_SPAN_SECOND;
        while (read ().red[1] != -2 && g_get_monotonic_time () < limit)
          {
            g_main_context_iteration (nullptr, false);
            g_usleep (1000);
          }
        _check (read ().red == triple{ 1, -2, 0 } && !editor.dragging ());
        auto *normalize = GTK_CHECK_BUTTON (field ("normalize_red"));
        _check (!gtk_check_button_get_active (normalize));
        gtk_check_button_set_active (normalize, true);
        _check (read ().normalize_red && read ().red == triple{ 1, -2, 0 });
        undo_one ();
        _check (!gtk_check_button_get_active (normalize));
        undo_one ();
        _check (read () == hue);
        gtk_notebook_set_current_page (tabs, 0);
        for (const auto *key :
             { "red_r", "red_g", "red_b", "green_r", "green_g", "green_b",
               "blue_r", "blue_g", "blue_b" })
          {
            auto *slider = field (key);
            const auto limits = bauhaus::visible_limits (slider);
            const std::string_view name = key;
            const int initial
                = name == "red_r" || name == "green_g" || name == "blue_b";
            _check (limits.min == -2 && limits.max == 2 && limits.digits == 3
                    && limits.reset == initial
                    && gtk_widget_get_sensitive (slider));
            number (key, -.51);
            _check (find_instance (*editor.current (), id)->params.get (key)
                    == -.51f);
            bauhaus::reset (slider);
            _check (read () == hue);
          }
        gtk_drop_down_set_selected (GTK_DROP_DOWN (field ("adaptation")), 4);
        _check (!gtk_widget_get_visible (GTK_WIDGET (source)));
        undo_one ();
        auto *button = field ("picker");
        g_signal_emit_by_name (button, "clicked");
        _check (bool (receive));
        checker.invalidate ();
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
        std::optional<bool> validating;
        std::function<void ()> respond;
        checker.request = [&] (const checker_request &request, auto receiver)
          {
            validating = request.validate;
            checker_reading data{ request, {}, editor.current ()->working };
            const auto convert
                = matrix_of (working_profile (data.working).from_xyz);
            data.input_from_xyz = convert;
            for (const auto &patch : chart (request.chart).patches)
              {
                cmsCIEXYZ xyz;
                cmsLab2XYZ (nullptr, &xyz, &patch.reference);
                const auto rgb
                    = applied (convert, { { xyz.X, xyz.Y, xyz.Z } });
                data.sums.push_back ({ float (rgb.n[0]), float (rgb.n[1]),
                                       float (rgb.n[2]), 1 });
              }
            respond = [receiver, data] { receiver (data); };
          };
        auto *buttons
            = gtk_widget_get_last_child (gtk_expander_get_child (chart_box));
        auto *validate = gtk_widget_get_first_child (buttons);
        auto *recompute = gtk_widget_get_next_sibling (validate);
        auto *accept = gtk_widget_get_last_child (buttons);
        const auto activate = [] (GtkWidget *action, const char *name)
          {
            gtk_test_accessible_assert_property (
                action, GTK_ACCESSIBLE_PROPERTY_LABEL, name);
            _check (GTK_IS_DRAWING_AREA (
                gtk_button_get_child (GTK_BUTTON (action))));
            g_signal_emit_by_name (action, "clicked");
          };
        const auto text = [&]
          {
            auto *report = gtk_widget_get_prev_sibling (buttons);
            return std::string_view (gtk_label_get_text (GTK_LABEL (report)));
          };
        const auto report = [&]
          {
            return text ().starts_with ("Profile quality report: very good")
                   && text ().contains ("output ΔE: avg. 0.00; max. 0.00")
                   && text ().contains (
                       "Normalization values\nexposure compensation:")
                   && text ().contains ("black offset:");
          };
        _check (!gtk_widget_get_sensitive (accept));
        activate (validate, "validate");
        auto placed = hue;
        placed.checker_box = checker_request{}.corners;
        _check (validating == true && read () == placed);
        const auto placed_edit = editor.current ();
        const auto entries = editor.revisions ().size ();
        save ();
        activate (validate, "validate");
        _check (editor.current () == placed_edit
                && editor.revisions ().size () == entries);
        respond ();
        _check (report () && !gtk_widget_get_sensitive (accept)
                && !text ().contains ("input ΔE")
                && !text ().contains ("Profile data"));
        if (!raw)
          _check (text ().contains (
              "exposure compensation: +1.00 EV\nblack offset: +0.1250"));
        activate (recompute, "recompute");
        _check (validating == false && !report ()
                && editor.current () == placed_edit);
        checker.invalidate ();
        respond ();
        _check (!report () && !gtk_widget_get_sensitive (accept));
        activate (recompute, "recompute");
        illuminate (triple{ 1, 1, 1 });
        respond ();
        _check (report () && gtk_widget_get_sensitive (accept)
                && text ().contains ("input ΔE: avg. 0.00; max. 0.00")
                && text ().contains ("WB ΔE: avg. 0.00; max. 0.00")
                && text ().contains ("Profile data\nilluminant:")
                && text ().contains ("matrix in adaptation space:\n+1.0000"));
        checker.invalidate ();
        _check (!report () && !gtk_widget_get_sensitive (accept));
        activate (recompute, "recompute");
        respond ();
        activate (accept, "accept");
        _check (read () != placed
                && read ().checker_box == placed.checker_box);
        undo_one ();
        _check (read () == placed);
        undo_one ();
        _check (read () == hue);
        _check (panels.reset (id));
        _check (!gtk_expander_get_expanded (chart_box));
        _check (read ().illuminant
                == (raw ? scene_illuminant::pipeline
                        : scene_illuminant::daylight));
        save ();
        if (raw)
          {
            _check (gtk_widget_get_sensitive (field ("adaptation")));
            _check (image->actions.send (
                        editor.id (),
                        replace_settings{
                            id, s{ .illuminant = scene_illuminant::as_shot } })
                    == action_result::changed);
            const auto current = editor.current ();
            _check (illuminate
                    && !gtk_widget_get_sensitive (field ("adaptation")));
            illuminate (std::nullopt);
            _check (_find (root, "CCT: undefined")
                    && _find (root, "the recorded illuminant is unavailable"));
            illuminate (triple{ 1, 1, 334.f / 333 });
            _check (_find (root, "CCT: 5491 K (invalid)")
                    && editor.current () == current);
            checker.invalidate ();
            _check (!_find (root, "CCT: 5491 K (invalid)"));
            illuminate (triple{ 1, 1, 334.f / 333 });
            gtk_drop_down_set_selected (source,
                                        int (scene_illuminant::manual));
            _check (std::abs (read ().x - .333f) < 1e-6
                    && std::abs (read ().y - .333f) < 1e-6
                    && gtk_widget_get_sensitive (field ("adaptation")));
            undo_one ();
            undo_one ();
          }
        undo_one ();
        _check (read () == hue);
        g_signal_emit_by_name (button, "clicked");
        stale = GTK_WIDGET (g_object_ref (source));
      }
      const auto kept = editor.current ();
      illuminate (std::nullopt);
      receive ({ { { 1, 1, 1 }, {}, {} } });
      gtk_drop_down_set_selected (GTK_DROP_DOWN (stale), 0);
      _check (editor.current () == kept);
      g_object_unref (stale);
    }
  gtk_window_destroy (GTK_WINDOW (window));
}
