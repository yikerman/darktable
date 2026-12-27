/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/colorbalance/settings.h"
#include "runtime/analysis.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/desktop/theme.h"
#include "ui/gui/settings.hpp"
#include "ui/gui/workspace.hpp"
#include "ui/views/darkroom.hpp"

#include <cmath>
#include <source_location>

using namespace dt;
using ops::colorbalance_mode;
using ops::colorbalance_settings;

namespace
{
void
_wait (auto ready,
       std::source_location caller = std::source_location::current ())
{
  const auto deadline = g_get_monotonic_time () + 4 * G_TIME_SPAN_SECOND;
  while (!ready () && g_get_monotonic_time () < deadline)
    {
      while (g_main_context_iteration (nullptr, false))
        {
        }
      g_usleep (1000);
    }
  if (!ready ())
    g_error ("timeout at line %u", caller.line ());
}

GtkWidget *
_child (GtkWidget *w, auto accept)
{
  if (accept (w))
    return w;
  for (auto *child = gtk_widget_get_first_child (w); child;
       child = gtk_widget_get_next_sibling (child))
    if (auto *found = _child (child, accept))
      return found;
  return nullptr;
}

void
_click (GtkWidget *button)
{
  if (!button || !GTK_IS_BUTTON (button))
    g_error ("no button to click");
  g_signal_emit_by_name (button, "clicked");
}

void
_check_pickers (catalog_store &store, edit_events &events, version_id version,
                const std::filesystem::path &preferences)
{
  sample_receiver receive;
  const auto image = std::make_shared<bound_image> (store, version, events);
  auto &editor = image->document.editor;
  const auto id = editor.current ()->stack.back ().id;
  const auto params = [&] { return editor.current ()->stack.back ().params; };
  colorbalance_settings edge{ .lift = { 1, 2, .07f, 2 } };
  image->actions.send (editor.id (), replace_settings{ id, edge });
  auto *window = GTK_WINDOW (gtk_window_new ());
  auto *host = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  gtk_window_set_child (window, GTK_WIDGET (host));
  const picker_values sample{ { 50, 20, -10 },
                              { 20, 15, -10 },
                              { 80, 10, -5 } };
  {
    settings_store settings (preferences);
    panel_stack panels (
        host, store, image, events, {}, 0, editor_panels (), {}, {},
        [&] (instance_id picked, measurement_space space,
             sample_receiver callback)
          {
            if (picked != id || space != measurement_space::lab)
              g_error ("picker requested the wrong input");
            receive = std::move (callback);
          },
        {}, {}, { .preferences = &settings });
    gtk_window_present (window);
    _wait ([&] { return gtk_widget_get_mapped (GTK_WIDGET (window)); });
    if (!panels.focus (id))
      g_error ("failed to focus color balance");
    auto *hue = gtk_widget_get_next_sibling (panels.field (id, "lift_factor"));
    auto *sat = bauhaus::entry (gtk_widget_get_next_sibling (hue));
    const auto check_lift = [&] (double saturation)
      {
        if (params () != operation_values (edge)
            || std::abs (gtk_spin_button_get_value (sat) - saturation) > 1e-5)
          g_error ("lift saturation did not round trip");
      };
    check_lift (100);
    const float adjacent = std::nextafter (2.f, 0.f);
    edge.lift[2] = adjacent;
    image->actions.send (editor.id (), replace_settings{ id, edge });
    check_lift (100);
    edge.lift = { 1, adjacent, std::nextafter (adjacent, 0.f), adjacent };
    image->actions.send (editor.id (), replace_settings{ id, edge });
    check_lift (100. / 3);
    const auto picker = [&] (const char *field, bool hue = false)
      {
        auto *slider = panels.field (id, field);
        return gtk_widget_get_last_child (
            hue ? gtk_widget_get_next_sibling (slider) : slider);
      };
    const auto run = [&] (GtkWidget *button)
      {
        image->actions.send (
            editor.id (), replace_settings{ id, defaults ("colorbalance") });
        receive = {};
        _click (button);
        if (!receive)
          g_error ("picker did not ask for a sample");
        receive (sample);
      };
    const auto check = [&] (const char *field, float expected)
      {
        const auto actual = params ().get (field);
        if (std::abs (actual - expected) > .00002f)
          g_error ("%s is %f, expected %f", field, actual, expected);
      };
    const auto optimizer = [&] (const char *name)
      {
        auto *widget = gtk_widget_get_parent (panels.field (id, "mode"));
        return _child (
            widget,
            [name] (GtkWidget *w)
              {
                return GTK_IS_LABEL (w)
                       && g_strcmp0 (gtk_label_get_text (GTK_LABEL (w)), name)
                              == 0;
              });
      };
    auto *luma = optimizer ("optimize luma");
    auto *color = optimizer ("neutralize colors");
    if (!luma || !color)
      g_error ("missing optimizer");
    run (gtk_widget_get_next_sibling (luma));
    check ("lift_factor", .9499072f);
    check ("gamma_factor", .7492245f);
    check ("gain_factor", 1.6758744f);
    run (gtk_widget_get_next_sibling (color));
    check ("gain_red", .7804753f);
    check ("gain_green", 1.1284683f);
    check ("gain_blue", .7770011f);
    run (picker ("grey"));
    check ("grey", 18.418652f);

    run (picker ("lift_factor"));
    check ("lift_factor", .9701095f);
    run (picker ("gamma_factor"));
    check ("gamma_factor", 1.0000433f);
    run (picker ("gain_factor"));
    check ("gain_factor", 1.7642506f);
    run (picker ("lift_factor", true));
    check ("lift_red", .9481937f);
    run (picker ("gamma_factor", true));
    check ("gamma_red", .8283517f);
    run (picker ("gain_factor", true));
    check ("gain_red", .7804753f);

    if (!optimizer ("optimize luma from patches")
        || !optimizer ("neutralize colors from patches"))
      g_error ("three manual samples should change the optimizer labels");

    _click (picker ("grey"));
    auto stale = receive;
    _click (picker ("gain_factor"));
    const auto before = editor.current ();
    stale (sample);
    if (editor.current () != before)
      g_error ("a newer request should supersede the earlier picker");

    auto *mode = panels.field (id, "mode");
    auto *root = gtk_widget_get_parent (mode);
    auto *controls = gtk_widget_get_next_sibling (mode);
    auto *dropdown = _child (controls, [] (GtkWidget *w)
                               { return GTK_IS_DROP_DOWN (w); });
    gtk_drop_down_set_selected (GTK_DROP_DOWN (dropdown), 2);
    if (!panels.reset (id)
        || gtk_drop_down_get_selected (GTK_DROP_DOWN (dropdown)) != 0
        || !optimizer ("optimize luma") || !optimizer ("neutralize colors"))
      g_error ("module reset did not clear picker patches and restore HSL");
    const auto reset = editor.current ();
    gtk_drop_down_set_selected (GTK_DROP_DOWN (dropdown), 2);
    auto *layout
        = _child (root,
                  [] (GtkWidget *w)
                    {
                      return GTK_IS_BUTTON (w)
                             && g_strcmp0 (gtk_widget_get_tooltip_text (w),
                                           "click to cycle layout")
                                    == 0;
                    });
    _click (layout);
    _click (layout);
    if (editor.current () != reset)
      g_error ("panel presentation changed the edit");
    settings.save ();
    _click (picker ("grey"));
  }
  const auto before = editor.current ();
  receive (sample);
  if (editor.current () != before)
    g_error ("an unbound picker changed the edit");
  {
    settings_store settings (preferences);
    panel_stack panels (host, store, image, events, {}, 0, editor_panels (),
                        {}, {}, {}, {}, {}, { .preferences = &settings });
    if (!panels.focus (id))
      g_error ("failed to focus rebuilt color balance");
    auto *mode = panels.field (id, "mode");
    auto *controls = gtk_widget_get_next_sibling (mode);
    auto *dropdown = _child (controls, [] (GtkWidget *w)
                               { return GTK_IS_DROP_DOWN (w); });
    if (gtk_drop_down_get_selected (GTK_DROP_DOWN (dropdown)) != 2
        || !_child (gtk_widget_get_parent (mode),
                    [] (GtkWidget *w) { return GTK_IS_NOTEBOOK (w); }))
      g_error ("color balance presentation did not survive reopening");
  }
  gtk_window_destroy (window);
}
}

int
main ()
{
  cases::profile paths;
  auto *app = gtk_application_new ("org.darktable.test.colorbalance",
                                   G_APPLICATION_NON_UNIQUE);
  if (!g_application_register (G_APPLICATION (app), nullptr, nullptr)
      || !apply_theme (gdk_display_get_default (),
                       { .colors = palette::dark, .icons = true })
              .empty ())
    return 1;

  catalog_store store (paths.database);
  edit_events events;
  work_queue workers (2);
  const auto path = paths.output / "chart.tif";
  cases::write_chart (path);
  const auto version = import_source (store, events, path);
  const colorbalance_settings adjusted{ .gain = { 1, 1.15f, 1, 1 },
                                        .saturation = .75f,
                                        .saturation_out = 1.25f };
  save_preset (store, "red gain",
               { adjusted, { "gain_red", "saturation", "saturation_out" } });
  auto *host = open_window (app, "color balance");
  {
    darkroom room (app, store, events, workers, host);
    if (!room.open (version))
      return 2;
    _wait ([&] { return !room.busy (); });
    if (!room.add_operation ("colorbalance"))
      return 3;
    auto &editor = room.current ()->document.editor;
    const auto id = editor.current ()->stack.back ().id;
    auto *panels = room.panels ();
    if (!panels->focus (id) || panels->focused () != id)
      return 4;
    auto *mode = panels->field (id, "mode");
    auto *in = panels->field (id, "saturation");
    auto *out = panels->field (id, "saturation_out");
    auto *red = panels->field (id, "gain_red");
    auto *grey = panels->field (id, "grey");
    auto *contrast = panels->field (id, "contrast");
    auto *root = gtk_widget_get_parent (mode);
    auto *display = gtk_widget_get_next_sibling (mode);
    const auto dropdown = [] (GtkWidget *w)
      {
        return GTK_DROP_DOWN (
            _child (w, [] (GtkWidget *c) { return GTK_IS_DROP_DOWN (c); }));
      };
    const auto number = [] (GtkWidget *w)
      { return gtk_spin_button_get_value (bauhaus::entry (w)); };
    const auto type = [] (GtkWidget *w, double value)
      { gtk_spin_button_set_value (bauhaus::entry (w), value); };
    const auto values = [&]
      { return present (find_instance (*editor.current (), id)).params; };

    if (gtk_drop_down_get_selected (dropdown (mode)) != 1
        || gtk_drop_down_get_selected (dropdown (display)) != 0
        || gtk_widget_get_visible (red) || number (in) != 100
        || number (out) != 100 || number (grey) != 18
        || number (contrast) != 0)
      return 5;
    const auto initial = editor.current ();
    gtk_drop_down_set_selected (dropdown (display), 1);
    if (initial != editor.current () || !gtk_widget_get_visible (red))
      return 6;
    type (in, 75);
    type (out, 125);
    type (red, .15);
    if (values () != operation_values (adjusted))
      return 7;

    room.history (false);
    if (values ().get ("gain_red") != 1 || number (red) != 0)
      return 8;
    room.history (true);
    if (values () != operation_values (adjusted)
        || std::abs (number (red) - .15) > 1e-6)
      return 9;
    for (const auto choice : { 2u, 0u, 1u })
      {
        gtk_drop_down_set_selected (dropdown (mode), choice);
        if (values ().as<colorbalance_settings> ().mode
                != colorbalance_mode (choice)
            || gtk_widget_get_visible (gtk_widget_get_parent (in))
                   != (choice != 2))
          return 10;
      }

    const auto layout
        = _child (root,
                  [] (GtkWidget *w)
                    {
                      return GTK_IS_BUTTON (w)
                             && g_strcmp0 (gtk_widget_get_tooltip_text (w),
                                           "click to cycle layout")
                                    == 0;
                    });
    for (const auto choice : { 1, 2, 0 })
      {
        _click (layout);
        const auto notebook
            = _child (root, [] (GtkWidget *w) { return GTK_IS_NOTEBOOK (w); });
        if (bool (notebook) != (choice == 2)
            || panels->field (id, "gain_red") != red)
          return 11;
      }
    gtk_drop_down_set_selected (dropdown (display), 2);
    auto *gain = panels->field (id, "gain_factor");
    auto *hue = gtk_widget_get_next_sibling (gain);
    auto *sat = gtk_widget_get_next_sibling (hue);
    type (hue, 120);
    type (sat, 20);
    const auto tinted = values ().as<colorbalance_settings> ();
    if (std::abs (tinted.gain[1] - .8f) > 1e-6f
        || std::abs (tinted.gain[2] - 1.2f) > 1e-6f
        || std::abs (tinted.gain[3] - .8f) > 1e-6f
        || !gtk_widget_get_visible (hue))
      return 12;

    bauhaus::reset (in);
    if (values ().get ("saturation") != 1)
      return 13;
    if (!panels->reset (id)
        || values () != operation_values (colorbalance_settings{})
        || number (sat) != 0 || number (red) != 0 || number (out) != 100)
      return 14;
    if (!panels->preset (id, "red gain")
        || values () != operation_values (adjusted))
      return 15;
    const auto expected = editor.current ();
    _wait (
        [&]
          {
            return *document_session::open (store, version).editor.current ()
                   == *expected;
          });
  }
  {
    darkroom room (app, store, events, workers, host);
    if (!room.open (version))
      return 16;
    _wait ([&] { return !room.busy (); });
    const auto &item
        = room.current ()->document.editor.current ()->stack.back ();
    if (item.params != operation_values (adjusted)
        || !room.panels ()->focus (item.id))
      return 17;
    auto *in = room.panels ()->field (item.id, "saturation");
    auto *out = room.panels ()->field (item.id, "saturation_out");
    if (gtk_spin_button_get_value (bauhaus::entry (in)) != 75
        || gtk_spin_button_get_value (bauhaus::entry (out)) != 125)
      return 18;
  }
  _check_pickers (store, events, version, paths.config / "colorbalance.conf");
  gtk_window_destroy (host);
  workers.drain ();
  g_object_unref (app);
}
