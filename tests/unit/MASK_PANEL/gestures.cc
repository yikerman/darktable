/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/crop/settings.h"
#include "ops/exposure/settings.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include "ui/views/darkroom.hpp"

#include <cmath>
#include <future>
#include <source_location>

using namespace dt;

namespace
{
void
_check (bool ok, std::source_location at = std::source_location::current ())
{
  if (!ok)
    g_error ("failed at %u", at.line ());
}
void
_wait (auto ready, std::source_location at = std::source_location::current ())
{
  const auto end = g_get_monotonic_time () + 5 * G_TIME_SPAN_SECOND;
  while (!ready () && g_get_monotonic_time () < end)
    {
      while (g_main_context_iteration (nullptr, false))
        {
        }
      g_usleep (1000);
    }
  _check (ready (), at);
}
GtkWidget *
_find (GtkWidget *root, std::string_view name)
{
  if (name == gtk_widget_get_name (root))
    return root;
  for (auto *w = gtk_widget_get_first_child (root); w;
       w = gtk_widget_get_next_sibling (w))
    if (auto *hit = _find (w, name))
      return hit;
  return nullptr;
}
}

int
main ()
{
  cases::profile profile;
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.panel", G_APPLICATION_NON_UNIQUE);
  _check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  catalog_store store (profile.database);
  edit_events events;
  work_queue workers{ 2 };
  auto file = profile.output / "sample.tif";
  cases::write_chart (file);
  const auto id = import_source (store, events, file);
  auto saved = document_session::open (store, id);
  auto value = *saved.editor.current ();
  constexpr instance_id target{ 15 };
  value.working = DT_COLORSPACE_LIN_REC709;
  value.stack = { { target, exposure_settings{ 1 } },
                  { { 16 }, crop_settings{ .2f, 0, .8f, 1 } } };
  saved.editor.apply (cases::valid (value));
  _check (saved.save (store, events));
  darkroom room (app, store, events, workers);
  gtk_window_set_title (room.window (), "mask-panel-test");
  _check (room.open (id));
  _wait ([&] { return !room.busy (); });
  auto bound = room.current ();
  auto &session = bound->document.editor;
  auto *canvas = room.canvas ();
  auto *window = GTK_WIDGET (room.window ());
  room.panels ()->show (panel_page::masks);
  auto path = [&] { return _find (window, "mask-path"); };
  _wait ([&] { return path () && gtk_widget_get_mapped (path ()); });
  auto settle = [&]
    {
      while (g_main_context_iteration (nullptr, false))
        {
        };
      gtk_test_widget_wait_for_draw (canvas);
    };
  auto run = [&] (const std::string &input)
    {
      const auto cmd
          = "xdotool search --onlyvisible --name ^mask-panel-test$ " + input;
      int status;
      _check (g_spawn_command_line_sync (cmd.c_str (), nullptr, nullptr,
                                         &status, nullptr)
              && !status);
      settle ();
    };
  auto at = [&] (double x, double y)
    {
      const auto p = canvas_mapping (canvas).value ().forward ({ x, y });
      graphene_point_t start{ float (p.x), float (p.y) }, end;
      _check (gtk_widget_compute_point (canvas, window, &start, &end));
      const int scale = gtk_widget_get_scale_factor (canvas);
      return std::format (" mousemove --window %1 {} {} ",
                          std::lround (scale * end.x),
                          std::lround (scale * end.y));
    };
  auto click = [&]
    {
      g_signal_emit_by_name (path (), "clicked");
      settle ();
    };
  auto root = session.current ();
  click ();
  const auto home = canvas_mapping (canvas).value ();
  pan_canvas (canvas, 1e5, -1e5);
  const auto creating = canvas_mapping (canvas).value ();
  _check (
      std::abs (creating.origin.x - home.origin.x - .65 * 3 * home.scale) < .01
      && std::abs (creating.origin.y - home.origin.y + .65 * 3 * home.scale)
             < .01);
  fit_canvas (canvas);
  run (at (.3, .4) + "click 1" + at (1.7, .4) + "click 1 key Escape");
  _check (session.current () == root && session.revisions ().size () == 1);
  click ();
  run ("keydown ctrl" + at (.3, .4) + "click 1" + at (1.7, .4) + "click 1"
       + at (1.7, 1.6) + "click 1" + at (.3, 1.6)
       + "click 1 keyup ctrl click 3");
  _wait ([&] { return session.current () != root && !room.busy (); });
  auto knots = [&]
    {
      const auto &forms = session.current ()->masks;
      const auto &group = std::get<mask_group> (
          forms.at (*session.current ()->stack.front ().coverage).value);
      return std::get<stroke> (forms.at (group.members.front ().child).value)
          .knots;
    };
  _check (session.revisions ().size () == 2 && knots ().size () == 4);
  for (const double zoom : { 1., 1.3 })
    {
      zoom_canvas (canvas, canvas_mapping (canvas)->forward ({ 1, 1 }), zoom);
      settle ();
      const auto original = session.current ();
      const auto count = session.revisions ().size ();
      run (at (.3, .4) + "mousedown 1" + at (.45, .5) + at (.6, .7)
           + "mouseup 1");
      _wait (
          [&]
            {
              return !session.dragging () && session.current () != original;
            });
      _check (session.revisions ().size () == count + 1);
      const auto node = knots ().front ().point;
      _check (std::abs (node.x - .42) < .01 && std::abs (node.y - .4) < .01);
      run ("keydown shift" + at (1.7, 1.) + "click 1 keyup shift");
      _wait ([&] { return knots ().size () == 5; });
      _check (std::abs (knots ()[2].point.x - .64) < .01
              && std::abs (knots ()[2].point.y - .5) < .01);
      run (at (1.7, 1.) + "click 3");
      _wait ([&] { return knots ().size () == 4; });
      _check (session.revisions ().size () == count + 3);
      for (int i = 0; i < 3; ++i)
        room.history (false);
      _check (session.current () == original);
      _check (
          bound->actions.send (session.id (), set_mask_lock{ target, true })
          == action_result::changed);
      settle ();
      _check (!gtk_widget_is_sensitive (path ()));
      auto locked = session.current ();
      if (zoom == 1)
        {
          run (at (.3, .4) + "mousedown 1" + at (.6, .7) + "mouseup 1");
          _check (canvas_mapping (canvas)->origin == home.origin);
        }
      run (at (.3, .4) + "click 3 key Delete");
      _check (session.current () == locked);
      _check (
          bound->actions.send (session.id (), set_mask_lock{ target, false })
          == action_result::changed);
      settle ();
      click ();
      run ("key Escape");
      auto *shape = _find (window, "mask-edit");
      _check (shape);
      g_signal_emit_by_name (shape, "clicked");
      settle ();
    }
  // the first node moves beyond the crop, but is still on the original
  set_magnification (canvas, { zoom_mode::small });
  run (at (.3, .4) + "mousedown 1" + at (-.8, .4) + "mouseup 1");
  _wait (
      [&]
        {
          return !room.busy ()
                 && std::abs (knots ().front ().point.x - .14) < .01;
        });
  fit_canvas (canvas);
  pan_canvas (canvas, -1e5, 1e5);
  _check (canvas_mapping (canvas)->origin == home.origin);
  pan_canvas (canvas, 1e5, 0);
  const auto node = canvas_mapping (canvas)->forward ({ -.8, .4 });
  _check (std::abs (node.x - .5 * gtk_widget_get_width (canvas)
                    - .03 * 3 * home.scale)
          < 2);
  run (at (-.8, .4) + "mousedown 1" + at (-.65, .4) + "mouseup 1");
  _wait (
      [&]
        {
          return !room.busy ()
                 && std::abs (knots ().front ().point.x - .17) < .01;
        });
  room.history (false);
  room.history (false);
  fit_canvas (canvas);
  _wait ([&] { return !room.busy (); });
  settle ();
  auto *add = _find (window, "mask-channel-R");
  _check (add);
  graphene_rect_t channel_box;
  _check (gtk_widget_compute_bounds (add, window, &channel_box));
  const auto scale = gtk_widget_get_scale_factor (window);
  const auto x = std::lround (
      scale * (channel_box.origin.x + .5 * channel_box.size.width));
  const auto y = std::lround (
      scale * (channel_box.origin.y + .5 * channel_box.size.height));
  const auto previous = session.current ();
  const auto preview = std::format (
      "mousemove --window %1 {} {} keydown Shift_L click 1 keyup Shift_L", x,
      y);
  run (preview);
  _wait ([&] { return !room.busy (); });
  _check (session.current () == previous
          && room.view (false)->accepted ()->frame->channel.has_value ());
  run (preview);
  _wait ([&] { return !room.busy (); });
  _check (session.current () == previous
          && !room.view (false)->accepted ()->frame->channel.has_value ());
  g_signal_emit_by_name (_find (window, "mask-channel-R"), "clicked");
  settle ();
  _wait ([&] { return !room.busy () && _find (window, "mask-pick-input"); });
  auto *picker = _find (window, "mask-pick-input");
  g_signal_emit_by_name (picker, "clicked");
  _wait (
      [&]
        {
          return !room.busy ()
                 && room.view (false)
                        ->accepted ()
                        ->frame->channel.has_value ();
        });
  const auto prior = session.current ();
  const auto baseline = session.revisions ().size ();
  run (at (.55, 1) + "mousedown 1" + at (1.45, 1) + "mouseup 1");
  _wait ([&] { return session.current () != prior && !room.busy (); });
  _check (session.revisions ().size () == baseline + 1);
  room.history (false);
  _check (session.current () == prior);

  settle ();
  _wait ([&] { return !room.busy (); });
  auto *green = _find (window, "mask-channel-G");
  _check (green && gtk_widget_compute_bounds (green, window, &channel_box));
  const auto preview_green = std::format (
      "mousemove --window %1 {} {} keydown Shift_L click 1 keyup Shift_L",
      std::lround (scale
                   * (channel_box.origin.x + .5 * channel_box.size.width)),
      std::lround (scale
                   * (channel_box.origin.y + .5 * channel_box.size.height)));
  run (preview_green);
  _wait ([&] { return !room.busy (); });
  const auto visible = room.view (false)->accepted ();
  _check (visible->request->options.channel.value ().component
          == mask_channel::green);
  // the first two cropped chart pixels in row one are green and blue
  _check (visible->frame->channel.value () (0, 1) > .99f
          && visible->frame->channel.value () (1, 1) < .01f);
  run (at (.1, 1) + "mousedown 1" + at (1.2, 1) + "mouseup 1");
  _wait ([&] { return session.current () != prior && !room.busy (); });
  const auto &masks = session.current ()->masks;
  const auto &group = std::get<mask_group> (
      masks.at (*session.current ()->stack.front ().coverage).value);
  const auto &red
      = std::get<parametric> (masks.at (group.members.back ().child).value);
  _check (red.component == mask_channel::red && red.bands[0].enabled
          && !red.bands[1].enabled);
  _check (red.bands[0].limits[2] < .001f
          && std::abs (red.bands[0].limits[3] - .01f) < .001f);

  // hold both workers while the same row gets a newer display request
  const auto current = session.current ();
  std::promise<void> release;
  auto hold = [gate = release.get_future ().share ()] (std::stop_token)
    { gate.wait (); };
  auto one = workers.submit (hold), two = workers.submit (hold);
  run (at (.3, .1) + "mousedown 1" + at (1.6, .2) + "mouseup 1");
  const auto old = room.view (false)->accepted ()->id;
  run (preview_green);
  release.set_value ();
  _check (!room.view (false)->current (old));
  _wait ([&] { return !room.busy (); });
  settle ();
  _check (session.current () == current);
}
