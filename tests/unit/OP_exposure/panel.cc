/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/input.h"
#include "runtime/analysis.h"
#include "runtime/frame_output.h"
#include "session/prepare_import.h"
#include "tests/unit/RAW_LAYOUT/fixtures.h"
#include "tests/unit/RECIPES/menu.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/settings.hpp"
#include "ui/libs/modulegroups.hpp"

#include <algorithm>
#include <cmath>
#include <source_location>

using namespace dt;

static void
_check (bool ok, std::source_location at = std::source_location::current ())
{
  if (!ok)
    g_error ("exposure panel failed at %u", at.line ());
}

static bool
_label (GtkWidget *w, std::string_view text)
{
  if (GTK_IS_LABEL (w) && gtk_label_get_text (GTK_LABEL (w)) == text)
    return true;
  for (auto *child = gtk_widget_get_first_child (w); child;
       child = gtk_widget_get_next_sibling (child))
    if (_label (child, text))
      return true;
  return false;
}

int
main ()
{
  const cases::profile paths;
  g_log_set_writer_func (cases::popup_log, nullptr, nullptr);
  gtk_init ();
  settings_store preferences (paths.config / "prefs");
  catalog_store store (paths.database);
  edit_events events;
  work_queue workers;
  const auto file = paths.output / "meter.dng";
  cases::write_bayer (file);
  const auto original = std::make_shared<decoded_image> (
      decode_source (pinned_source::read (file).value ()));
  original->facts.camera_bias = 1;
  original->facts.highlight_bias = 2;
  const auto facts = camera_exposure (original->facts);
  const auto versions
      = import_photos (store, events, std::array{ prepare_import (file) });
  const auto image = std::make_shared<bound_image> (store, versions.front (),
                                                    events, facts);
  auto &editor = image->document.editor;
  const auto id
      = std::ranges::find_if (editor.current ()->stack, [] (const instance &i)
                                { return i.params.is<exposure_settings> (); })
            ->id;
  const auto read = [&]
    {
      return find_instance (*editor.current (), id)
          ->params.as<exposure_settings> ();
    };
  const auto undo_one = [&]
    {
      _check (image->actions.send (editor.id (), undo{})
              == action_result::changed);
    };
  const auto save = [&]
    {
      _check (image->document.save (store, events));
      const auto copy = document_session::open (store, versions.front ());
      _check (*copy.editor.current () == *editor.current ());
    };
  GtkWidget *window = gtk_window_new ();
  auto *host = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  gtk_window_set_child (GTK_WINDOW (window), GTK_WIDGET (host));
  sample_receiver callback;
  GtkWidget *stale;
  {
    panel_stack panels (
        host, store, image, events, facts, .25f, editor_panels (), {}, {},
        [&] (picker_control control, prepare_sample prepare)
          {
            _check (id == control.id
                    && control.space == measurement_space::working);
            callback = prepare ();
          },
        original, {}, { .preferences = &preferences }, &workers);
    gtk_window_present (GTK_WINDOW (window));
    _check (panels.focus (id));
    auto *mode = GTK_DROP_DOWN (panels.field (id, "deflicker"));
    auto *ev = panels.control (id);
    auto *black = panels.field (id, "black");
    auto *bias = GTK_CHECK_BUTTON (panels.field (id, "compensate_bias"));
    auto *highlight
        = GTK_CHECK_BUTTON (panels.field (id, "compensate_highlights"));
    _check (gtk_widget_get_sensitive (GTK_WIDGET (mode))
            && gtk_widget_get_visible (GTK_WIDGET (highlight)));
    _check (
        editor.revisions ().size () == 1
        && _label (GTK_WIDGET (bias), "compensate camera exposure (+1.0 EV)")
        && _label (GTK_WIDGET (highlight),
                   "highlight preservation mode (2.0 EV)"));
    gtk_check_button_set_active (highlight, false);
    _check (!read ().compensate_highlights);
    undo_one ();
    _check (gtk_check_button_get_active (highlight));
    gtk_spin_button_set_value (bauhaus::entry (ev), 1.5);
    const auto manual = editor.current ();
    gtk_drop_down_set_selected (mode, 1);
    _check (read ().deflicker && read ().ev == 1.5f
            && editor.revisions ().size () == 3);
    auto *target = panels.field (id, "target");
    gtk_spin_button_set_value (bauhaus::entry (target), -2);
    gtk_spin_button_set_value (
        bauhaus::entry (panels.field (id, "percentile")), 100);
    const auto before = editor.current ();
    const auto request
        = capture_request (before, image->document.resources,
                           { .region = photo_bounds (*before, *original, {}),
                             .readings = { id } });
    const auto frame
        = make_frame (*request, evaluate_photo (request, *original));
    auto *correction
        = gtk_widget_get_last_child (gtk_widget_get_next_sibling (target));
    _check (_label (correction, ""));
    panels.publish (frame.readings);
    _check (_label (correction, "-2.00 EV") && editor.current () == before
            && editor.revisions ().size () == 5);
    save ();
    gtk_drop_down_set_selected (mode, 0);
    _check (!read ().deflicker && read ().ev == 1.5f
            && gtk_spin_button_get_value (bauhaus::entry (ev)) == 1.5);
    for (int i = 0; i < 4; ++i)
      undo_one ();
    _check (editor.current () == manual);
    auto *menu = panels.menu (id);
    _check (menu && cases::activate_preset (menu, "magic lantern defaults"));
    _check (read ()
            == exposure_settings{ .deflicker = true,
                                  .compensate_highlights = false });
    menu = panels.menu (id);
    _check (
        menu
        && cases::activate_preset (menu, "scene-referred default (default)"));
    _check (read () == default_exposure (true, true, false, .25f));
    auto *mapping = GTK_EXPANDER (gtk_widget_get_next_sibling (black));
    gtk_expander_set_expanded (mapping, true);
    auto *area = GTK_DROP_DOWN (
        gtk_widget_get_first_child (gtk_expander_get_child (mapping)));
    auto *row = gtk_widget_get_next_sibling (GTK_WIDGET (area));
    auto *lightness
        = gtk_widget_get_last_child (gtk_widget_get_last_child (row));
    auto *button = gtk_widget_get_last_child (ev);
    auto pick = [&] (float value)
      {
        g_signal_emit_by_name (button, "clicked");
        callback ({ { { value, value, value }, {}, {} } });
      };
    gtk_drop_down_set_selected (area, 1);
    const auto unmodified = editor.current ();
    pick (.125f);
    const double measured = 116 * std::cbrt (.125 * std::exp2 (1.95)) - 16;
    _check (editor.current () == unmodified
            && std::abs (gtk_spin_button_get_value (bauhaus::entry (lightness))
                         - measured)
                   < .06);
    gtk_drop_down_set_selected (area, 0);
    gtk_spin_button_set_value (bauhaus::entry (lightness), 50);
    const double expected = std::log2 (std::pow (66. / 116., 3) / .125) - 1;
    _check (std::abs (read ().ev - expected) < .0001);
    const auto corrected = editor.current ();
    pick (0);
    _check (editor.current () == corrected);
    _check (panels.reset (id) && _label (row, "L : N/A"));
    undo_one ();
    _check (editor.current () == corrected);
    save ();
    g_signal_emit_by_name (button, "clicked");
    stale = GTK_WIDGET (g_object_ref (mode));
  }
  const auto kept = editor.current ();
  callback ({ { { 1, 1, 1 }, {}, {} } });
  gtk_drop_down_set_selected (GTK_DROP_DOWN (stale), 1);
  _check (editor.current () == kept);
  g_object_unref (stale);
  for (bool floating : { false, true })
    {
      const auto path = paths.output / (floating ? "float.dng" : "rgb.tif");
      if (floating)
        cases::write_sensor (path, { input_kind::bayer, 32, true });
      else
        cases::write_chart (path);
      const auto decoded = std::make_shared<decoded_image> (
          decode_source (pinned_source::read (path).value ()));
      const auto imported
          = import_photos (store, events, std::array{ prepare_import (path) });
      const auto own = camera_exposure (decoded->facts);
      const auto other = std::make_shared<bound_image> (
          store, imported.front (), events, own);
      auto &session = other->document.editor;
      const instance_id extra{ 42 };
      _check (
          other->actions.send (session.id (),
                               add_instance{ { extra, exposure_settings{} } })
          == action_result::changed);
      const auto before = session.current ();
      panel_stack panels (host, store, other, events, own, 0, editor_panels (),
                          {}, {}, {}, decoded);
      _check (!gtk_widget_get_sensitive (panels.field (extra, "deflicker")));
      _check (!gtk_widget_get_visible (
          panels.field (extra, "compensate_highlights")));
      _check (session.current () == before);
    }
  gtk_window_destroy (GTK_WINDOW (window));
  preferences.save ();
  _check (settings_store (preferences.file ())
              .text ("plugins/darkroom/exposure", "mapping")
          == "1");
}
