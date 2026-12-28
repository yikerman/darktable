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
#include <semaphore>
#include <source_location>

using namespace dt;

static void
_check (bool ok, std::source_location site = std::source_location::current ())
{
  if (!ok)
    g_error ("failed at %u", site.line ());
}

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
  _check (ready (), site);
}

static void
_settle ()
{
  const auto end = g_get_monotonic_time () + 200 * G_TIME_SPAN_MILLISECOND;
  while (g_get_monotonic_time () < end)
    {
      while (g_main_context_iteration (nullptr, false))
        {
        }
      g_usleep (1000);
    }
}

static void
_send (const std::string &sequence)
{
  int status;
  const auto command
      = "xdotool search --onlyvisible --name ^dt-canvas$ " + sequence;
  if (!g_spawn_command_line_sync (command.c_str (), nullptr, nullptr, &status,
                                  nullptr)
      || status)
    g_error ("could not replay %s", sequence.c_str ());
}

static std::string
_move (GtkWidget *widget, pixel_point p)
{
  const graphene_point_t from{ float (p.x), float (p.y) };
  graphene_point_t to;
  _check (gtk_widget_compute_point (
      widget, GTK_WIDGET (gtk_widget_get_root (widget)), &from, &to));
  return "mousemove --window %1 " + std::to_string (int (to.x)) + " "
         + std::to_string (int (to.y)) + " ";
}

static std::optional<panel_context> panel;
static GtkWidget *pick_button;

// records what a tool is told
struct probe
{
  std::optional<instance_id> target{};
  int begun = 0, moved = 0, finished = 0, canceled = 0, ended = 0,
      accepted = 0, scrolled = 0, drawn = 0;
  int entered = 0, left = 0;
  std::optional<pixel_point> input{}; // the pointer in the input of the target
  std::shared_ptr<canvas_claim> claim{};

  canvas_tool
  tool (std::optional<instance_id> unframed = {})
  {
    canvas_tool t{
      .drag =
          [this] (drag_phase phase, pointer_sample p,
                  const canvas_frame &frame)
        {
          ++(phase == drag_phase::begin    ? begun
             : phase == drag_phase::update ? moved
             : phase == drag_phase::end    ? finished
                                           : canceled);
          if (const auto view = frame.project (*target))
            input = view->reverse (frame.map.reverse ({ p.x, p.y }));
          else
            input.reset ();
          return true;
        },
      .hover
      = [this] (auto p, const canvas_frame &) { ++(p ? entered : left); },
      .scroll = [this] (pointer_sample, double, double, const canvas_frame &)
        { return ++scrolled > 0; },
      .overlay = [this] (GtkSnapshot *, const canvas_frame &) { ++drawn; },
      .key = [this] (tool_key key)
        { return key == tool_key::accept && ++accepted; },
      .ended = [this] { ++ended; }
    };
    if (unframed)
      t.view = [unframed] (render_options &options)
        { unframe (options, *panel->editor.current (), *unframed); };
    return t;
  }
};

static panel_content
_panel (const panel_context &context, instance_id)
{
  panel.emplace (context);
  pick_button = gtk_button_new_with_label ("frame");
  return { pick_button };
}

static bool
_near (std::optional<pixel_point> p, pixel_point expected)
{
  return p && std::abs (p->x - expected.x) < .05
         && std::abs (p->y - expected.y) < .05;
}

int
main ()
{
  cases::profile paths;
  auto *app = gtk_application_new ("org.darktable.test.canvas",
                                   G_APPLICATION_NON_UNIQUE);
  _check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  catalog_store store (paths.database);
  edit_events events;
  work_queue queue{ 2 };
  const auto file = paths.output / "chart.tif";
  cases::write_chart (file); // 5 x 3
  const auto photo = import_source (store, events, file);
  const instance_id light{ 1 }, frame{ 2 };
  auto doc = document_session::open (store, photo);
  auto initial = *doc.editor.current ();
  initial.working = DT_COLORSPACE_LIN_REC709;
  initial.stack = { { light, exposure_settings{ 1 } },
                    { frame, crop_settings{ .2f, 0, .8f, 1 } } };
  doc.editor.apply (cases::valid (initial));
  _check (doc.save (store, events));

  const panel_definition panels[]{ { "exposure", "exposure", nullptr },
                                   { "crop", "crop", _panel } };
  auto *window = GTK_WINDOW (gtk_application_window_new (app));
  gtk_window_set_title (window, "dt-canvas");
  gtk_window_set_decorated (window, false);
  gtk_window_set_default_size (window, 700, 420);
  probe a{ frame }, b{ frame }, c{ frame };
  {
    darkroom room (app, store, events, queue, window);
    room.set_panels (panels);
    _check (room.open (photo));
    const auto ready = [&] { return !room.busy () && room.error ().empty (); };
    _wait (ready);
    auto *canvas = room.canvas ();
    const auto image = room.current ();
    auto &actions = image->actions;
    auto &editor = image->document.editor;
    const auto shown = [&] { return canvas_mapping (canvas)->bounds; };
    const auto at = [&] (point_in<space::shown> sample)
      { return _move (canvas, canvas_mapping (canvas)->forward (sample)); };
    _send ("windowraise windowfocus --sync");
    _wait ([&] { return gtk_window_is_active (window); });
    gtk_test_widget_wait_for_draw (canvas);
    _check (shown () == pixel_rect{ 0, 0, 3, 3 });

    // the view of a tool shows what the crop hides. the edit stays
    const auto original = editor.current ();
    a.claim = panel->take_canvas (a.tool (frame));
    _wait ([&] { return ready () && shown () == pixel_rect{ 0, 0, 5, 3 }; });
    gtk_test_widget_wait_for_draw (canvas);
    _check (a.claim->active () && a.drawn && editor.current () == original);
    const auto map = canvas_mapping (canvas).value ();
    _send (at ({ 0, 1 }) + "click 4 mousedown 1");
    _wait ([&] { return a.begun && a.scrolled; });
    _check (_near (a.input, { 0, 1 }) && a.entered);
    _send (at ({ 4, 2 }) + "mouseup 1");
    _wait ([&] { return a.finished == 1; });
    _check (_near (a.input, { 4, 2 }) && !a.canceled
            && canvas_mapping (canvas)->origin.x == map.origin.x
            && canvas_mapping (canvas)->scale == map.scale);

    // a new render waits behind two busy workers. the pointer still refers
    // to the photograph on screen, not to the crop that will replace it
    std::counting_semaphore<2> entered{ 0 }, release{ 0 };
    for (int i = 0; i < 2; ++i)
      (void)queue.submit (
          [&] (std::stop_token)
            {
              entered.release ();
              release.acquire ();
              return 0;
            });
    entered.acquire ();
    entered.acquire ();
    b.claim = panel->take_canvas (b.tool ());
    _check (a.ended == 1 && !a.claim->active () && b.claim->active ()
            && !b.ended);
    actions.send (editor.id (),
                  replace_settings{ frame, crop_settings{ .4f, 0, .8f, 1 } });
    _check (room.busy () && shown () == pixel_rect{ 0, 0, 5, 3 });
    _send (at ({ 4, 1 }) + "click 1");
    _wait ([&] { return b.finished == 1; });
    _check (_near (b.input, { 4, 1 }));
    release.release (2);
    _wait ([&] { return ready () && shown () == pixel_rect{ 0, 0, 2, 3 }; });
    _send (at ({ 1, 1 }) + "click 1");
    _wait ([&] { return b.finished == 2; });
    _check (_near (b.input, { 3, 1 }));

    // taking the canvas during a drag cancels it once. the rest of the
    // drag reaches neither tool and does not pan
    _send (at ({ 0, 0 }) + "mousedown 1");
    _wait ([&] { return b.begun == 3; });
    const auto place = canvas_mapping (canvas)->origin;
    c.claim = panel->take_canvas (c.tool ());
    _check (b.canceled == 1 && b.ended == 1 && !b.claim->active ());
    const auto moves = b.moved;
    _send (at ({ 1, 2 }) + "mouseup 1");
    _settle ();
    _check (b.moved == moves && b.finished == 2 && !c.begun && !c.moved
            && !c.finished && canvas_mapping (canvas)->origin.x == place.x
            && canvas_mapping (canvas)->origin.y == place.y);
    b.claim.reset ();
    _check (c.claim->active () && b.ended == 1 && !c.ended);

    // escape cancels the drag first and then the tool. keys also work from a
    // panel
    _send (at ({ 0, 0 }) + "mousedown 1");
    _wait ([&] { return c.begun == 1; });
    _send ("key Escape");
    _wait ([&] { return c.canceled == 1; });
    _send ("mouseup 1");
    _settle ();
    _check (c.claim->active () && !c.finished);
    room.panels ()->focus (frame);
    _check (!gtk_widget_has_focus (canvas));
    _send ("key Escape");
    _wait ([&] { return c.ended == 1; });
    _check (!c.claim->active ());
    c.claim = panel->take_canvas (c.tool ());
    gtk_widget_grab_focus (canvas);
    _send ("key KP_Enter");
    _wait ([&] { return c.accepted == 1; });
    _check (c.claim->active ());
    c.claim.reset ();
    _check (c.ended == 1);
    const auto pan = canvas_mapping (canvas)->origin;
    _send (at ({ 0, 0 }) + "mousedown 1");
    _send (at ({ 1, 0 }) + "mouseup 1");
    _wait ([&] { return canvas_mapping (canvas)->origin.x > pan.x + 20; });
    fit_canvas (canvas);

    // unbinding ends a tool whose view named the removed instance
    a = { frame };
    a.claim = panel->take_canvas (a.tool (frame));
    _wait ([&] { return ready () && shown () == pixel_rect{ 0, 0, 5, 3 }; });
    actions.send (editor.id (), delete_instance{ frame });
    _check (a.ended == 1 && !a.claim->active ());
    _wait ([&] { return !room.busy (); });
    _check (room.error ().empty ()
            && room.view ()->accepted ()->request->options.unframed.empty ());
    actions.send (editor.id (), undo{});
    _wait (ready);

    // the owner releases without being told, and the view goes with it
    b = { frame };
    b.claim = panel->take_canvas (b.tool (frame));
    _wait ([&] { return ready () && shown () == pixel_rect{ 0, 0, 5, 3 }; });
    b.claim.reset ();
    _wait ([&] { return ready () && shown () == pixel_rect{ 0, 0, 2, 3 }; });
    _check (!b.ended);

    // the color picker and the masks are tools like any other
    c = { frame };
    c.claim = panel->take_canvas (c.tool ());
    std::optional<picker_values> picked;
    _check (room.panels ()->focus (frame));
    panel->pick_area (
        { pick_button, frame, measurement_space::working },
        [&] { return [&] (const picked_colors &v) { picked = v.input; }; });
    _check (c.ended == 1);
    _wait (ready);
    _check (picked.has_value ());
    picked.reset ();
    _send (at ({ 0, 1 }) + "mousedown 1");
    _send (at ({ 1.7, 1 }) + "mouseup 1");
    _wait ([&] { return picked.has_value (); });
    // the crop shows columns 2 and 3, at twice the light
    const auto &one = cases::chart[7], &two = cases::chart[8];
    for (int i = 0; i < 3; ++i)
      _check (std::abs (picked->mean[i] - (one[i] + two[i])) < 1e-4);
    c.claim = panel->take_canvas (c.tool ());
    room.panels ()->show (panel_page::masks);
    _wait ([&] { return c.ended == 2; });
    room.panels ()->show (panel_page::modules);
    _settle ();

    // another photograph ends the tool, also during a drag. its view stays
    // behind
    c = { frame };
    c.claim = panel->take_canvas (c.tool (frame));
    _wait ([&] { return ready () && shown () == pixel_rect{ 0, 0, 5, 3 }; });
    _send (at ({ 0, 0 }) + "mousedown 1");
    _wait ([&] { return c.begun == 1; });
    _check (room.open (photo));
    _wait ([&] { return ready () && room.current () != image; });
    _check (c.canceled == 1 && c.ended == 1 && !c.claim->active ());
    const auto plain = [] (const darkroom &shown)
      {
        const auto image = shown.view ()->accepted ();
        return image->request->options.unframed.empty ()
               && image->frame->pixels.bounds () == pixel_rect{ 0, 0, 2, 3 };
      };
    _check (plain (room));
    _send ("mouseup 1");

    // so does closing the window
    a = { frame };
    a.claim = panel->take_canvas (a.tool (frame));
    _wait (ready);
    gtk_test_widget_wait_for_draw (canvas);
    _send (at ({ 0, 0 }) + "mousedown 1");
    _wait ([&] { return a.begun == 1; });
    gtk_window_close (window);
    _check (a.canceled == 1 && a.ended == 1 && !a.claim->active ()
            && !a.finished);

    // the claim of the closed editor outlives it without reaching the next one
    darkroom next (app, store, events, queue);
    _check (next.open (photo));
    _wait ([&] { return !next.busy (); });
    _check (next.error ().empty () && plain (next));
  }
  a.claim->redraw ();
  a.claim.reset ();
  panel.reset ();
  queue.drain ();
  while (g_main_context_iteration (nullptr, false))
    {
    }
  _check (!gtk_application_get_windows (app));
  g_object_unref (app);
}
