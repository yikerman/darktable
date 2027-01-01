/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/libs/scopes.hpp"
#include "dt_hl_scope_average_cpu.h"
#include "dt_hl_scope_coordinates_cpu.h"
#include "dt_hl_scope_wave_cpu.h"
#include "dt_hl_vectorscope_cpu.h"
#include "ops/colorharmonizer/panel.hpp"
#include "ops/highlights/settings.h"
#include "runtime/photo.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/PICKER_CONTROLS/widgets.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/workspace.hpp"
#include "ui/views/darkroom.hpp"
#include "ui/views/inspection.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <source_location>

using namespace dt;
using namespace dt::ops;
using Halide::Runtime::Buffer;

static void
_check (bool success,
        std::source_location where = std::source_location::current ())
{
  if (!success)
    g_error ("scope check failed at %u", where.line ());
}

static void
_grid ()
{
  dt_color_target_t target{ DT_COLORSPACE_SRGB, "",
                            DT_INTENT_RELATIVE_COLORIMETRIC, 0, 203 };
  _check (scope_grid (target).empty ());
  target.peak = 1000;
  for (const auto type : { DT_COLORSPACE_PQ_P3, DT_COLORSPACE_PQ_REC2020 })
    {
      target.type = type;
      const auto grid = scope_grid (target);
      _check (grid.size () == 6);
      for (const auto &line : grid)
        {
          // invert ST 2084 independently of the forward transfer used by the
          // scope
          const double p = std::pow (line.position, 32. / 2523);
          const double nits
              = 1e4
                * std::pow ((p - 3424. / 4096)
                                / (2413. / 128 - 2392. / 128 * p),
                            16384. / 2610);
          const int expected = line.peak ? 1000 : std::stoi (line.label);
          _check (std::abs (nits - expected) < expected * .00025);
          _check (line.white == (expected == 203));
          g_print ("%s at %.6f\n", line.label.c_str (), line.position);
        }
      _check (grid.back ().peak && grid.back ().label == "peak 1000");
      _check (grid[3].white && grid[3].label == "203 nits");
    }
  for (const auto type : { DT_COLORSPACE_HLG_P3, DT_COLORSPACE_HLG_REC2020 })
    {
      target.type = type;
      auto grid = scope_grid (target);
      _check (grid.size () == 3);
      for (int i = 0; i < 3; ++i)
        {
          _check (grid[i].position == (i + 1) * .25
                  && grid[i].label == std::format ("{}%", 25 * (i + 1)));
          _check (grid[i].white == (i == 2) && !grid[i].peak);
        }
    }
}

static void
_patches ()
{
  constexpr sample_format format{ color_model::rgb, channel_role::padding };
  auto input = image_buffer::allocate ({ 8, -1, 4, 2 }, format);
  for (int x = 0; x < 4; ++x)
    for (int y = 0; y < 2; ++y)
      for (int c = 0; c < 4; ++c)
        input (x + 8, y - 1, c) = c == x / 2 ? float (1 - y) : 0.f;
  auto means = image_buffer::allocate ({ 0, 0, 2, 1 }, format);
  _check (!dt_hl_scope_average_cpu (input.raw (), means.raw ()));
  for (int c = 0; c < 3; ++c)
    for (int i = 0; i < 2; ++i)
      _check (means (i, 0, c) == (i == c ? .5f : 0.f));
  const auto &m = working_profile (DT_COLORSPACE_LIN_REC709).to_xyz;
  Buffer<float, 3> xy (2, 1, 2);
  Buffer<float, 1> hues (7);
  hues.fill (0);
  hues (2) = .472217f;
  const auto project = [&] (int type)
    {
      _check (!dt_hl_scope_coordinates_cpu (
          means.raw (), hues.raw_buffer (), type, m[0], m[1], m[2], m[3], m[4],
          m[5], m[6], m[7], m[8], xy.raw_buffer ()));
    };
  project (0);
  for (int i = 0; i < 2; ++i)
    {
      const double X = m[3 * i] * .5, Y = m[3 * i + 1] * .5,
                   Z = m[3 * i + 2] * .5;
      const double L = 116 * std::cbrt (Y) - 16;
      const double x = X / (X + Y + Z), y = Y / (X + Y + Z),
                   d = -2 * x + 12 * y + 3;
      _check (std::abs (xy (i, 0, 0) - 13 * L * (4 * x / d - .209159146))
              < .001);
      _check (std::abs (xy (i, 0, 1) - 13 * L * (9 * y / d - .488075321))
              < .001);
      g_print ("patch %d Luv %.6f %.6f\n", i, xy (i, 0, 0), xy (i, 0, 1));
    }
  project (1);
  _check (xy (0, 0, 0) > 0 && xy (0, 0, 1) > 0 && xy (1, 0, 0) < 0
          && xy (1, 0, 1) > 0);
  project (2);
  _check (std::abs (xy (0, 0, 0) - .005) < 1e-7 && xy (0, 0, 1) == 0);
  _check (std::abs (xy (1, 0, 0) + .004924) < 1e-6
          && std::abs (xy (1, 0, 1) - .000868) < 1e-6);
  Buffer<uint8_t, 2> graph (384, 384);
  _check (!dt_hl_vectorscope_cpu (xy.raw_buffer (), .01f, 1.f, 0,
                                  graph.raw_buffer ()));
  _check (graph (287, 191) > 250 && graph (97, 208) > 250);
  for (int vertical : { 0, 1 })
    for (float top : { 1.f, 8.f / 9 })
      {
        Buffer<uint8_t, 3> wave (vertical ? 160 : 4, vertical ? 2 : 160, 3);
        _check (!dt_hl_scope_wave_cpu (input.raw (), 1, vertical, top,
                                       wave.raw_buffer ()));
        const int white = top == 1 ? 159 : 142;
        _check (wave (vertical ? white : 0, vertical ? 0 : white, 0) > 250);
        _check (wave (vertical ? white : 2, vertical ? 0 : white, 1) > 250);
        _check (wave (vertical ? white : 2, vertical ? 1 : white, 0) == 0);
      }
}

static void
_wait (auto ready,
       std::source_location site = std::source_location::current ())
{
  const auto deadline = g_get_monotonic_time () + 8 * G_TIME_SPAN_SECOND;
  while (!ready () && g_get_monotonic_time () < deadline)
    {
      while (g_main_context_iteration (nullptr, false))
        {
        }
      g_usleep (1000);
    }
  _check (ready (), site);
}

static void
_send (std::string sequence)
{
  int status = 0;
  g_print ("%s\n", sequence.c_str ());
  _check (g_spawn_command_line_sync (
              ("xdotool search --onlyvisible --name ^dt-scope$ " + sequence)
                  .c_str (),
              nullptr, nullptr, &status, nullptr)
          && !status);
}

static bool
_marker (GtkWidget *graph, bool center)
{
  gtk_test_widget_wait_for_draw (graph);
  const int w = gtk_widget_get_width (graph),
            h = gtk_widget_get_height (graph);
  g_autoptr (GdkPaintable) paintable = gtk_widget_paintable_new (graph);
  auto *snapshot = gtk_snapshot_new ();
  gdk_paintable_snapshot (paintable, GDK_SNAPSHOT (snapshot), w, h);
  g_autoptr (GskRenderNode) node = gtk_snapshot_free_to_node (snapshot);
  _check (node);
  auto *surface = cairo_image_surface_create (CAIRO_FORMAT_ARGB32, w, h);
  auto *cr = cairo_create (surface);
  gsk_render_node_draw (node, cr);
  cairo_surface_flush (surface);
  const auto *data = cairo_image_surface_get_data (surface);
  const int stride = cairo_image_surface_get_stride (surface);
  int white = 0;
  for (int y = center ? h / 2 - 6 : 0; y < (center ? h / 2 + 6 : h / 4); ++y)
    for (int x = center ? w / 2 - 6 : 0; x < (center ? w / 2 + 6 : w); ++x)
      {
        const auto *p = data + y * stride + 4 * x;
        if (std::min ({ p[0], p[1], p[2] }) > 220)
          ++white;
      }
  cairo_destroy (cr);
  cairo_surface_destroy (surface);
  return white >= 4;
}

using readings = std::vector<picker_values>;

static panel_content
_probe (const panel_context &, instance_id)
{
  auto *widget = gtk_label_new (nullptr);
  auto &curves = gtk::attach<readings> (widget);
  return { .widget = widget,
           .primary = widget,
           .samples = [&curves] (auto working, auto)
             { curves.assign (working.begin (), working.end ()); } };
}

static void
_markers (darkroom &room, work_queue &queue, instance_id exposure)
{
  const std::array panels{ panel_definition{ "exposure", "exposure",
                                             _probe } };
  room.set_panels (panels);
  _check (room.panels ()->focus (exposure));
  auto *widget = room.panels ()->control (exposure);
  auto &curves = present (gtk::attached<readings> (widget));
  auto *mode = gtk_widget_get_first_child (room.scopes ());
  gtk_drop_down_set_selected (GTK_DROP_DOWN (mode), 5);
  _wait ([&] { return !room.busy (); });
  screen_picker picker (room, queue, nullptr);
  const auto view = room.view ();
  const auto original = view->accepted ();
  const auto show = [&] (auto working, auto output, bool gray)
    {
      auto image = *original->request->closure.root;
      image.working = working;
      image.output.type = output;
      auto request = capture_request (cases::valid (image),
                                      original->request->closure.resources,
                                      original->request->options);
      auto frame = std::make_shared<render_frame> (*original->frame);
      auto pixels = image_buffer::allocate (
          { 0, 0, 5, 3 }, { color_model::rgb, channel_role::padding });
      for (int y = 0; y < 3; ++y)
        for (int x = 0; x < 5; ++x)
          for (int c = 0; c < 4; ++c)
            pixels (x, y, c) = c == 3 || (x >= 2 && (gray || c == 0));
      frame->scope = scope_image{ pixels, request->delivery };
      _check (view->accept (view->request (request), frame));
      picker.refresh ();
    };
  const auto wait = [&] { _wait ([&] { return !picker.busy (); }); };
  auto *button
      = cases::picker_widget (picker.widget (), "pick color from image");
  auto *add = cases::picker_widget (picker.widget (), "add sample");
  show (DT_COLORSPACE_LIN_REC709, DT_COLORSPACE_SRGB, true);
  g_autoptr (GListModel) controls = gtk_widget_observe_controllers (button);
  for (guint i = 0; i < g_list_model_get_n_items (controls); ++i)
    {
      g_autoptr (GObject) c = G_OBJECT (g_list_model_get_item (controls, i));
      if (GTK_IS_GESTURE_CLICK (c)
          && gtk_gesture_single_get_button (GTK_GESTURE_SINGLE (c))
                 == GDK_BUTTON_SECONDARY)
        g_signal_emit_by_name (c, "pressed", 1, 2., 2.);
    }
  wait ();
  _check (gtk_widget_get_sensitive (add));
  g_signal_emit_by_name (add, "clicked");
  wait ();
  _check (curves.size () == 1);
  const double middle = std::pow ((.5 + .055) / 1.055, 2.4);
  g_print ("sRGB midpoint %.6f\n", curves.front ().mean[0]);
  _check (std::abs (curves.front ().mean[0] - middle) < 1e-5);
  _check (curves.front ().minimum[0] == 0
          && std::abs (curves.front ().maximum[0] - 1) < 1e-5);

  show (DT_COLORSPACE_LIN_REC709, DT_COLORSPACE_SRGB, false);
  wait ();
  auto *stat
      = GTK_DROP_DOWN (cases::picker_widget (picker.widget (), "statistic"));
  auto *overlay = mode;
  while (overlay && !GTK_IS_OVERLAY (overlay))
    overlay = gtk_widget_get_next_sibling (overlay);
  _check (overlay);
  auto *graph = gtk_overlay_get_child (GTK_OVERLAY (overlay));
  auto *display = cases::sample_marks (picker.widget ());
  _check (!gtk_check_button_get_active (display));
  gtk_check_button_set_active (display, true);
  gtk_drop_down_set_selected (stat, 1);
  _wait ([&] { return _marker (graph, true); });
  gtk_drop_down_set_selected (stat, 2);
  _wait ([&] { return _marker (graph, false); });
  gtk_check_button_set_active (display, false);
  _wait ([&] { return !_marker (graph, false); });
  _check (curves.size () == 1);
  gtk_check_button_set_active (display, true);
  _wait ([&] { return _marker (graph, false); });

  g_signal_emit_by_name (button, "clicked");
  wait ();
  _check (!gtk_widget_get_sensitive (add));
  g_signal_emit_by_name (button, "clicked");
  wait ();
  _check (gtk_widget_get_sensitive (add));
  g_signal_emit_by_name (add, "clicked");
  wait ();
  auto *row = gtk_widget_get_last_child (
      gtk_widget_get_prev_sibling (GTK_WIDGET (display)));
  auto *lock = gtk_widget_get_prev_sibling (gtk_widget_get_last_child (row));
  gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (lock), true);
  wait ();
  _check (curves.size () == 2 && std::abs (curves.back ().mean[0] - 1) < 1e-5);
  show (DT_COLORSPACE_LIN_REC2020, DT_COLORSPACE_BRG, false);
  wait ();
  const auto &red = curves.back ().mean;
  g_print ("locked red in Rec.2020 %.6f %.6f %.6f\n", red[0], red[1], red[2]);
  _check (std::abs (red[0] - .6274f) < .0002f
          && std::abs (red[1] - .0691f) < .0002f
          && std::abs (red[2] - .0164f) < .0002f);
  _wait ([&] { return _marker (graph, false); });
}

static void
_locked_marker (darkroom &room)
{
  _check (room.add_operation (highlights_settings{}));
  auto *mode = gtk_widget_get_first_child (room.scopes ());
  gtk_drop_down_set_selected (GTK_DROP_DOWN (mode), 5);
  _wait ([&] { return !room.busy (); });
  const auto view = room.view ();
  const auto image = view->accepted ();
  const auto &stack = image->request->closure.root->stack;
  const auto item = std::ranges::find_if (
      stack,
      [] (const instance &i) { return i.params.is<highlights_settings> (); });
  _check (item != stack.end ());
  auto data = std::make_shared<render_frame> (*image->frame);
  auto gray = image_buffer::allocate (
      { 0, 0, 2, 2 }, { color_model::rgb, channel_role::alpha });
  for (int y = 0; y < 2; ++y)
    for (int x = 0; x < 2; ++x)
      for (int c = 0; c < 4; ++c)
        gray (x, y, c) = c == 3 ? 1.f : .5f;
  data->scope = scope_image{ gray, data->delivery };
  _check (view->accept (view->request (image->request), data));

  auto *picker = room.color_picker ();
  auto *button = cases::picker_widget (picker, "pick color from image");
  auto *add = cases::picker_widget (picker, "add sample");
  g_signal_emit_by_name (button, "clicked");
  _wait ([&] { return gtk_widget_get_sensitive (add); });
  g_signal_emit_by_name (add, "clicked");
  _wait ([&] { return !room.busy (); });
  auto *remove = cases::picker_widget (picker, "remove sample");
  auto *lock = gtk_widget_get_prev_sibling (remove);
  gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (lock), true);
  g_signal_emit_by_name (button, "clicked");
  gtk_check_button_set_active (cases::sample_marks (picker), true);
  auto *overlay = mode;
  while (overlay && !GTK_IS_OVERLAY (overlay))
    overlay = gtk_widget_get_next_sibling (overlay);
  _check (overlay);
  auto *graph = gtk_overlay_get_child (GTK_OVERLAY (overlay));
  _wait ([&] { return !room.busy () && _marker (graph, true); });
  auto tool = claim_canvas (
      room.canvas (), { .view = [id = item->id] (render_options &o)
                          {
                            o.view = view_of<highlights_settings> (
                                id,
                                highlights_view{ highlight_mask::clipped });
                          } });
  _wait ([&] { return !room.busy (); });
  _check (room.panel_frame () && view->accepted ()->frame->mask_displayed);
  const auto prior = room.panel_frame ();
  const auto photo = room.current ();
  _check (photo->actions.send (
              photo->document.editor.id (),
              replace_settings{ item->id, highlights_settings{ .clip = .5f } })
          == action_result::changed);
  _wait ([&] { return !room.busy (); });
  _check (room.panel_frame () != prior
          && view->accepted ()->frame->mask_displayed);
  _wait ([&] { return _marker (graph, true); });
  gtk_widget_set_visible (room.scopes (), false);
  _wait ([&] { return !room.busy (); });
  _check (!room.panel_frame () && view->accepted ()->frame->mask_displayed);
  gtk_widget_set_visible (room.scopes (), true);
  _wait ([&] { return !room.busy () && _marker (graph, true); });
  g_signal_emit_by_name (remove, "clicked");
  _wait ([&] { return !_marker (graph, true); });
  tool.reset ();
  room.history (false);
  room.history (false);
  _wait ([&] { return !room.busy (); });
}

int
main ()
{
  cases::profile paths;
  _grid ();
  _patches ();
  auto *app = gtk_application_new ("org.darktable.test.scopes",
                                   G_APPLICATION_NON_UNIQUE);
  _check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  work_queue queue{ 2 };
  edit_events events;
  catalog_store store (paths.database);
  const auto file = paths.output / "chart.tif";
  cases::write_chart (file);
  const auto id = import_source (store, events, file);
  auto *window = open_window (app, "dt-editor");
  gtk_window_set_default_size (window, 580, 400);
  {
    darkroom room (app, store, events, queue, window);
    room.set_panels ({});
    _check (room.open (id));
    _wait ([&] { return !room.busy (); });
    _check (room.error ().empty ());
    auto image = room.current ();
    auto &editor = image->document.editor;
    room.add_exposure ();
    _check (room.add_operation (colorharmonizer_settings{}));
    _wait ([&] { return !room.busy (); });
    const auto original = editor.current ();
    const auto find = [&] (std::string_view name)
      {
        const auto it
            = std::ranges::find_if (original->stack, [&] (const instance &item)
                                      { return item.params.name == name; });
        _check (it != original->stack.end ());
        return it->id;
      };
    const auto exposure = find ("exposure"),
               harmonizer = find ("colorharmonizer");

    constexpr std::array options{
      "off",    "picker",      "histogram", "waveform",
      "parade", "vectorscope", "split",     static_cast<const char *> (nullptr)
    };
    auto selector = gtk::hold (
        GTK_DROP_DOWN (gtk_drop_down_new_from_strings (options.data ())));
    gtk_drop_down_set_selected (selector.get (), 2);
    work_queue graphs;
    scopes display (room, nullptr, graphs, selector.get ());
    auto *host = open_window (app, "dt-scope");
    gtk_window_set_decorated (host, false);
    gtk_window_set_default_size (host, 320, 180);
    gtk_window_set_child (host, display.widget ());
    gtk_window_present (host);
    gtk_test_widget_wait_for_draw (display.widget ());
    const auto view = room.view ();
    const auto frame = view->accepted ();
    auto pixels = std::make_shared<render_frame> (*frame->frame);
    const auto decoded
        = decode_original (*original, image->document.resources);
    const auto output = render_dispatch ().render (frame->request, decoded);
    pixels->scope = scope_image{ delivery_channels (*frame->request, output),
                                 frame->request->delivery };
    _check (view->accept (view->request (frame->request), pixels));
    display.refresh ();
    const auto x = gtk_widget_get_width (display.widget ())
                   * gtk_widget_get_scale_factor (display.widget ());
    const auto y = gtk_widget_get_height (display.widget ())
                   * gtk_widget_get_scale_factor (display.widget ()) / 2;
    const auto point = [&] (int a)
      { return std::format ("mousemove --window %1 {} {} ", a, y); };
    const auto n = editor.revisions ().size ();
    _send (point (x / 2) + "mousedown 1 " + point (x / 2 + x / 10)
           + "sleep .04 " + point (x / 2 + x / 5) + "mouseup 1");
    _wait ([&] { return editor.revisions ().size () > n; });
    _check (editor.revisions ().size () == n + 1 && !editor.dragging ());
    const auto current = present (find_instance (*editor.current (), exposure))
                             .params.as<exposure_settings> ();
    const auto before = present (find_instance (*original, exposure))
                            .params.as<exposure_settings> ();
    _check (std::abs ((current.ev - before.ev) - 1.4f) < .002f
            && current.black == before.black);
    room.history (false);
    _check (editor.current () == original);
    _wait ([&] { return !room.busy (); });

    _send (point (x / 10) + "mousedown 1 " + point (x / 5));
    _wait ([&]
             { return editor.dragging () && editor.current () != original; });
    const auto black = present (find_instance (*editor.current (), exposure))
                           .params.as<exposure_settings> ();
    _check (std::abs (black.black - before.black + .02f) < .0001f
            && black.ev == before.ev);
    gtk_widget_set_visible (display.widget (), false);
    _send ("mouseup 1");
    _check (!editor.dragging () && editor.current () == original);
    gtk_widget_set_visible (display.widget (), true);
    _wait ([&] { return !room.busy (); });

    for (const unsigned selection : { 3, 4, 5, 6 })
      {
        gtk_drop_down_set_selected (selector.get (), selection);
        _check (view->accept (view->request (frame->request), pixels));
        display.refresh ();
        if (selection == 5)
          {
            display.samples ({ { { 1.f, 0.f, 0.f }, pixels->scope->target },
                               { { 0.f, 1.f, 0.f }, pixels->scope->target } });
            gtk_widget_set_visible (display.widget (), false);
            gtk_widget_set_visible (display.widget (), true);
          }
        present (graphs.submit ([] (std::stop_token) {})).get ();
        gtk_test_widget_wait_for_draw (display.widget ());
      }

    panel_context context{ editor, image->actions, events, {}, 0 };
    context.harmony = display.services ();
    auto panel = colorharmonizer_panel (context, harmonizer);
    auto body = gtk::hold (panel.widget);
    auto updates = events.subscribe (
        [&] (const edit_event &event)
          {
            if (const auto *change = std::get_if<live_edit> (&event))
              panel.refresh (
                  present (find_instance (*change->root, harmonizer)));
          });
    _check (room.panels ()->focus (harmonizer));
    auto guide = [&]
      { return std::get<wheel_rule> (display.services ()->read_guide ()); };
    _check (gtk_drop_down_get_selected (selector.get ()) == 6);
    _check (guide () == wheel_rule{ harmony_rule::complementary, 228 });
    gtk_drop_down_set_selected (GTK_DROP_DOWN (panel.primary),
                                unsigned (harmony_rule::square));
    _check (guide ().rule == harmony_rule::square);
    _send (point (3 * x / 4) + "click 5");
    _wait ([&] { return guide ().rotation == 240; });
    const auto after
        = present (context.find<colorharmonizer_settings> (harmonizer));
    _check (std::abs (after.anchor_hue - harmony_to_ucs (240.f / 360))
            < .0001f);
    _check (room.panels ()->focus (exposure));
    const auto edit = editor.current ();
    _send (point (3 * x / 4) + "click 5");
    _wait ([&] { return guide ().rotation == 255; });
    _check (editor.current () == edit);
    auto *sync_row = gtk_widget_get_first_child (panel.widget);
    while (
        sync_row
        && !(GTK_IS_BOX (sync_row)
             && GTK_IS_CHECK_BUTTON (gtk_widget_get_first_child (sync_row))))
      sync_row = gtk_widget_get_next_sibling (sync_row);
    _check (sync_row);
    auto *sync = GTK_CHECK_BUTTON (gtk_widget_get_first_child (sync_row));
    gtk_check_button_set_active (sync, false);
    display.services ()->write_guide (wheel_rule{ harmony_rule::dyad, 90 });
    g_signal_emit_by_name (gtk_widget_get_last_child (sync_row), "clicked");
    const auto imported
        = present (context.find<colorharmonizer_settings> (harmonizer));
    _check (imported.rule == harmony_rule::dyad
            && gtk_drop_down_get_selected (selector.get ()) == 5);
    _check (std::abs (imported.anchor_hue - harmony_to_ucs (.25f)) < .0001f);
    panel.unbind ();
    gtk_window_destroy (host);
    _locked_marker (room);
    _markers (room, queue, exposure);
    bool left = false;
    room.leave (
        [&] (std::string error)
          {
            _check (error.empty ());
            left = true;
          });
    _wait ([&] { return left; });
  }
  gtk_window_destroy (window);
  g_object_unref (app);
}
