/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "core/work_queue.h"
#include "ops/rgbcurve/settings.h"
#include "runtime/analysis.h"
#include "session/chart/calibration.h"
#include "tests/unit/RECIPES/menu.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "tests/unit/support/render.h"
#include "ui/panels/operation_gui.hpp"

#include <cmath>
#include <fstream>
#include <source_location>

using namespace dt;

static void
_wait (auto ready,
       std::source_location site = std::source_location::current ())
{
  const auto deadline = g_get_monotonic_time () + 5 * G_TIME_SPAN_SECOND;
  while (!ready () && g_get_monotonic_time () < deadline)
    {
      while (g_main_context_iteration (nullptr, false))
        {
        }
      g_usleep (1000);
    }
  if (!ready ())
    g_error ("timed out on line %u", site.line ());
}

static GtkWindow *
_chooser ()
{
  const auto windows = gtk_window_get_toplevels ();
  for (guint i = 0; i < g_list_model_get_n_items (windows); ++i)
    {
      auto *w = GTK_WINDOW (g_list_model_get_item (windows, i));
      const bool match
          = gtk_widget_get_mapped (GTK_WIDGET (w))
            && !g_strcmp0 (gtk_window_get_title (w), "load chart calibration");
      g_object_unref (w);
      if (match)
        return w;
    }
  return nullptr;
}

static void
_send (const std::string &sequence)
{
  int status;
  if (!g_spawn_command_line_sync (("xdotool " + sequence).c_str (), nullptr,
                                  nullptr, &status, nullptr)
      || status)
    g_error ("could not replay %s", sequence.c_str ());
}

int
main ()
{
  cases::profile paths;
  g_log_set_writer_func (cases::popup_log, nullptr, nullptr);
  g_set_prgname ("darktable");
  g_set_application_name ("darktable");
  gtk_init ();
  catalog_store store (paths.database);
  edit_events events;
  const auto path = paths.output / "photo";
  std::ofstream (path) << "photo";
  const auto version = import_source (store, events, path);
  auto image = std::make_shared<bound_image> (store, version, events);
  auto &editor = image->document.editor;
  auto &actions = image->actions;
  const instance_id id{ 8 };
  actions.send (editor.id (), add_instance{ { id, defaults ("rgbcurve") } });
  const auto original = editor.current ();
  const auto values = [&] { return editor.current ()->stack.front ().params; };
  const auto current = [&] { return values ().as<ops::rgbcurve_settings> (); };
  work_queue workers;
  auto pixels = image_buffer::allocate (
      { 0, 0, 4, 4 }, { color_model::rgb, channel_role::alpha });
  const auto decoded = std::make_shared<const decoded_image> (
      cases::rgb_original (original->source, pixels));
  auto *host = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  auto *window = GTK_WINDOW (gtk_window_new ());
  gtk_window_set_title (window, "dt-rgbcurve");
  auto *scroll = GTK_SCROLLED_WINDOW (gtk_scrolled_window_new ());
  gtk_scrolled_window_set_policy (scroll, GTK_POLICY_NEVER,
                                  GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_child (scroll, GTK_WIDGET (host));
  gtk_window_set_default_size (window, 320, 440);
  gtk_window_set_child (window, GTK_WIDGET (scroll));
  sample_receiver callback;
  GtkWidget *retained;
  {
    panel_stack panels (
        host, store, image, events, {}, 0, editor_panels (), {}, {},
        [&] (picker_control control, prepare_sample prepare)
          {
            if (control.id == id
                && control.space == measurement_space::working)
              callback = prepare ();
          },
        decoded, {}, {}, &workers);
    gtk_window_present (window);
    if (!panels.focus (id))
      return 1;
    auto *mode = panels.control (id);
    auto *row = gtk_widget_get_next_sibling (mode);
    auto *tabs = gtk_widget_get_first_child (row);
    auto *red = GTK_TOGGLE_BUTTON (gtk_widget_get_first_child (tabs));
    auto *green
        = GTK_TOGGLE_BUTTON (gtk_widget_get_next_sibling (GTK_WIDGET (red)));
    auto *blue = GTK_TOGGLE_BUTTON (gtk_widget_get_last_child (tabs));
    auto *create = gtk_widget_get_last_child (row);
    auto *show = gtk_widget_get_prev_sibling (create);
    auto *graph = gtk_widget_get_next_sibling (row);
    auto *method = gtk_widget_get_next_sibling (graph);
    auto *linear = gtk_widget_get_next_sibling (method);
    auto *gray = gtk_widget_get_next_sibling (linear);
    auto *preserve = gtk_widget_get_next_sibling (gray);
    auto *load = gtk_widget_get_next_sibling (preserve);
    gtk_test_widget_wait_for_draw (graph);
    gtk_test_accessible_assert_property (
        GTK_ACCESSIBLE (graph), GTK_ACCESSIBLE_PROPERTY_LABEL, "rgb curve");
    const auto choose = [] (GtkWidget *widget, guint index)
      { gtk_drop_down_set_selected (GTK_DROP_DOWN (widget), index); };
    const auto selected = [] (GtkWidget *widget)
      { return gtk_drop_down_get_selected (GTK_DROP_DOWN (widget)); };
    if (gtk_widget_get_visible (tabs) || !gtk_widget_get_visible (preserve)
        || selected (preserve) != 1 || selected (method) != 2
        || gtk_widget_get_visible (linear))
      return 2;
    for (int i = 0; i < 7; ++i)
      {
        choose (preserve, i);
        if (current ().preserve_colors != i)
          return 3;
      }
    choose (mode, 1);
    if (!gtk_widget_get_visible (tabs) || gtk_widget_get_visible (preserve)
        || !gtk_toggle_button_get_active (red))
      return 4;
    gtk_test_widget_wait_for_draw (graph);
    _send ("search --onlyvisible --name ^dt-rgbcurve$ windowfocus --sync");
    const auto send_at
        = [&] (GtkWidget *widget, double u, double v, const char *sequence)
      {
        graphene_rect_t bounds;
        if (!gtk_widget_compute_bounds (widget, GTK_WIDGET (window), &bounds))
          g_error ("missing control");
        const auto scale = gtk_widget_get_scale_factor (widget);
        const int x = scale * (bounds.origin.x + u * bounds.size.width);
        const int y = scale * (bounds.origin.y + v * bounds.size.height);
        _send ("search --onlyvisible --name ^dt-rgbcurve$ mousemove "
               "--window %1 "
               + std::to_string (x) + " " + std::to_string (y) + " "
               + sequence);
      };
    send_at (graph, .5, .5, "mousedown 1");
    _wait ([&] { return editor.dragging ().has_value (); });
    send_at (graph, .5, .28, "");
    _wait ([&] { return current ().channels[0].points.size () == 3; });
    _send ("mouseup 1");
    _wait ([&] { return !editor.dragging (); });
    const auto edited = current ();
    if (edited.channels[1] != ops::rgb_curve{}
        || edited.channels[2] != ops::rgb_curve{}
        || std::abs (edited.channels[0].points[1].y - .72) > .01
        || !gtk_widget_has_focus (graph))
      return 5;
    _send ("key Up");
    _wait (
        [&]
          {
            return current ().channels[0].points[1].y
                   > edited.channels[0].points[1].y;
          });
    actions.send (editor.id (), undo{});
    if (current ().channels != edited.channels)
      return 6;

    choose (method, 0);
    gtk_toggle_button_set_active (green, true);
    if (selected (method) != 0)
      return 7;
    choose (method, 1);
    gtk_toggle_button_set_active (blue, true);
    for (const auto &curve : current ().channels)
      if (curve.method != interpolation::catmull_rom)
        return 8;
    actions.send (editor.id (), undo{});
    if (!gtk_toggle_button_get_active (blue) || selected (method) != 0)
      return 9;
    actions.send (editor.id (), redo{});
    if (selected (method) != 1)
      return 10;
    g_signal_emit_by_name (show, "clicked");
    if (!callback)
      return 11;
    const picker_values picked{ { .45f, .3f, .25f },
                                { .1f, .1f, .1f },
                                { .9f, .8f, .7f } };
    const auto unchanged = editor.current ();
    callback ({ picked, picked });
    if (editor.current () != unchanged)
      return 12;
    g_signal_emit_by_name (create, "clicked");
    auto stale = callback;
    gtk_toggle_button_set_active (green, true);
    stale ({ picked });
    if (editor.current () != unchanged)
      return 13;
    g_signal_emit_by_name (create, "clicked");
    callback ({ picked, picked });
    if (current ().channels[1].points.size () != 6
        || current ().channels[1].points[2].x != .3f
        || current ().channels[2].points.size () != 2
        || current ().channels[0].points != edited.channels[0].points)
      return 14;
    for (bool raise : { true, false })
      {
        callback = {};
        send_at (create, .5, .5,
                 raise ? "keydown ctrl click 1 keyup ctrl"
                       : "keydown shift click 1 keyup shift");
        _wait ([&] { return bool (callback); });
        callback (
            { picked, picked, raise ? GDK_CONTROL_MASK : GDK_SHIFT_MASK });
        const auto mid = current ().channels[1].points[2];
        if (std::abs (mid.x - (raise ? .25 : .35)) > 1e-6
            || std::abs (mid.y - (raise ? .35 : .25)) > 1e-6)
          g_error ("picker %d produced %f, %f", int (raise), mid.x, mid.y);
        actions.send (editor.id (), undo{});
      }
    if (!image->document.save (store, events)
        || *document_session::open (store, version).editor.current ()
               != *editor.current ())
      return 15;
    gtk_check_button_set_active (GTK_CHECK_BUTTON (gray), true);
    if (!current ().compensate_middle_grey
        || current ().channels[1].points[2].x < .6)
      return 16;
    actions.send (editor.id (), undo{});
    if (gtk_check_button_get_active (GTK_CHECK_BUTTON (gray)))
      return 17;
    gtk_toggle_button_set_active (red, true);
    send_at (graph, .5, .28, "mousedown 1");
    _wait ([&] { return editor.dragging ().has_value (); });
    send_at (graph, .4, .6, "");
    _wait ([&] { return current ().channels[0].points[1].x < .45; });
    _send ("key Escape mouseup 1");
    _wait ([&] { return !editor.dragging (); });
    if (current ().channels[0].points != edited.channels[0].points)
      return 18;
    send_at (graph, .5, .28, "click 3");
    _wait ([&] { return current ().channels[0].points.size () == 2; });
    send_at (graph, .35, .35, "keydown ctrl click 1 keyup ctrl");
    _wait ([&] { return current ().channels[0].points.size () == 3; });
    if (std::abs (current ().channels[0].points[1].y - .35) > .01)
      return 19;
    send_at (graph, .65, .4, "sleep .5 click --repeat 2 --delay 65 1");
    _wait ([&] { return current ().channels[0] == ops::rgb_curve{}; });
    if (current ().channels[1].points.size () != 6)
      return 20;
    for (const auto &choice : operation ("rgbcurve").presets)
      {
        if (!cases::activate_preset (panels.menu (id), choice.label)
            || values () != preset ("rgbcurve", choice))
          return 21;
      }
    auto reset = *original;
    reset.stack.front ().name = operation ("rgbcurve").presets.back ().label;
    if (!panels.reset (id) || *editor.current () != reset
        || gtk_widget_get_visible (tabs) || selected (method) != 2)
      return 22;
    const auto file = paths.home / "calibration.csv";
    const chart::calibration fitted{ "sample",
                                     "daylight",
                                     { { "a", { 30, 0, 0 }, { 35, 2, 3 } },
                                       { "b", { 100, 0, 0 }, { 100, 0, 0 } } },
                                     { 0, 0, .5, .45, 1, 1 } };
    {
      std::ofstream output (file);
      chart::write_csv (output, fitted);
    }
    g_signal_emit_by_name (load, "clicked");
    _wait ([] { return _chooser (); });
    auto *dialog = _chooser ();
    gtk_test_widget_wait_for_draw (GTK_WIDGET (dialog));
    _send ("search --onlyvisible --name '^load chart calibration$' "
           "windowfocus --sync key ctrl+l");
    _wait ([&] { return GTK_IS_EDITABLE (gtk_window_get_focus (dialog)); });
    gtk_editable_set_text (GTK_EDITABLE (gtk_window_get_focus (dialog)),
                           file.c_str ());
    _send ("key Return");
    _wait ([&] { return !_chooser () && gtk_widget_get_visible (linear); });
    if (selected (linear) != 3
        || values () != operation_values (ops::chart_rgbcurve (fitted.tone)))
      return 23;
    actions.send (editor.id (), undo{});
    if (gtk_widget_get_visible (linear))
      return 24;
    actions.send (editor.id (), redo{});
    if (!gtk_widget_get_visible (linear))
      return 25;
    const auto loaded = editor.current ();
    gtk_test_widget_wait_for_draw (graph);
    _send ("search --onlyvisible --name ^dt-rgbcurve$ windowfocus --sync");
    send_at (graph, .3, .3, "mousedown 1");
    _wait ([&] { return editor.dragging ().has_value (); });
    send_at (graph, .32, .35, "");
    _wait ([&] { return gtk_widget_get_visible (method); });
    _send ("mouseup 1");
    _wait ([&] { return !editor.dragging (); });
    if (selected (method) != 2
        || current ().channels.front ().points.size () != 4)
      return 27;
    actions.send (editor.id (), undo{});
    if (!gtk_widget_get_visible (linear) || editor.current () != loaded)
      return 28;
    g_signal_emit_by_name (create, "clicked");
    retained = mode;
    g_object_ref (retained);
  }
  const auto closed = editor.current ();
  gtk_drop_down_set_selected (GTK_DROP_DOWN (retained), 1);
  g_object_unref (retained);
  callback ({ { { .3f, .1f, .7f }, {}, {} } });
  gtk_window_destroy (window);
  if (editor.current () != closed || editor.dragging ())
    return 26;
}
