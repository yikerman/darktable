/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "core/variables.h"
#include "ops/lut3d/settings.h"
#include "ops/watermark/settings.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/PICKER_CONTROLS/widgets.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include "ui/views/darkroom.hpp"

#include <cmath>
#include <format>
#include <fstream>
#include <semaphore>
#include <source_location>

using namespace dt;
namespace
{
void
_check (bool ok,
        std::source_location caller = std::source_location::current ())
{
  if (!ok)
    g_error ("failed at %u", caller.line ());
}

void
_wait (auto ready,
       std::source_location caller = std::source_location::current ())
{
  const auto end = g_get_monotonic_time () + 8 * G_TIME_SPAN_SECOND;
  while (!ready () && g_get_monotonic_time () < end)
    {
      while (g_main_context_iteration (nullptr, false))
        {
        }
      g_usleep (1000);
    }
  _check (ready (), caller);
}

void
_projection ()
{
  const rect_in<space::input> photo{ 0, 0, 64, 48 };
  const auto measured = [&] (pixel_point press, pixel_point end)
    {
      const auto fraction
          = [] (pixel_point p) { return pixel_point{ p.x / 64, p.y / 48 }; };
      const sample_drag drag (nullptr, fraction (press), { 64, 48 }, 1);
      return drag.box (fraction (end))
          .region (unchanged<space::shown> (photo), photo);
    };
  _check (measured ({ -3, 24.5 }, { -3, 24.5 }) == pixel_rect{ 0, 23, 1, 2 });
  _check (!measured ({ 67, 24.5 }, { 67, 24.5 }));
  _check (measured ({ 12.25, 5.75 }, { -4, -5 }) == pixel_rect{ 0, 0, 13, 6 });
  _check (measured ({ 55.5, 42.25 }, { 67, 50 })
          == pixel_rect{ 54, 41, 10, 7 });
  _check (measured ({ -3, 24 }, { -4, 24 }) == pixel_rect{ 0, 23, 1, 2 });
  _check (measured ({ 67, 24 }, { 66, 24 }) == pixel_rect{ 63, 23, 1, 2 });
  const rect_in<space::input> bounds{ 0, 0, 32, 32 };
  for (bool warped : { false, true })
    {
      const transform<space::input, space::shown> map{
        { 0, 0, 16, 12 },
        {},
        [warped] (point_in<space::shown> p)
          {
            const double s = p.x + .5, t = p.y + .5;
            const double cross = warped ? (s - 4) * (t - 3) : 0;
            return point_in<space::input>{
              19.5 + (3 * s - 4 * t) / 5 + cross / 8,
              9.5 + (4 * s + 3 * t) / 5 + cross / 16
            };
          }
      };
      for (int scale : { 1, 2 })
        for (double device : { .375, 1., 2. })
          for (bool reversed : { true, false })
            {
              const canvas_transform screen{
                map.bounds, {}, { 19, 11 }, device / scale
              };
              const auto corner = [&] (double x, double y)
                {
                  const auto p = screen.reverse (
                      { 19 + x * device / scale, 11 + y * device / scale });
                  return pixel_point{ (p.x + .5) / 16, (p.y + .5) / 12 };
                };
              sample_box box{ corner (4, 3), corner (12, 9) };
              if (reversed)
                std::swap (box.start, box.end);
              const auto region = box.region (map, bounds);
              _check (region
                      == (warped ? pixel_rect{ 17, 16, 8, 8 }
                                 : pixel_rect{ 17, 16, 5, 7 }));
              _check (!box.region (map, { 0, 0, 10, 10 }));
            }
    }
}
struct panel
{
  panel_context context;
  std::array<GtkWidget *, 2> controls{};
};
panel_content
_probe (const panel_context &context, instance_id)
{
  auto *row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);
  auto &test = gtk::attach<panel> (row, context);
  for (auto &button : test.controls)
    {
      button = gtk_button_new_with_label ("pick");
      gtk_box_append (GTK_BOX (row), button);
    }
  return { row, {}, {}, row };
}
}

int
main ()
{
  cases::profile paths;
  _projection ();
  auto *app = gtk_application_new ("org.darktable.test.inspect",
                                   G_APPLICATION_NON_UNIQUE);
  _check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  {
    catalog_store store (paths.database);
    edit_events events;
    work_queue workers;
    const auto file = paths.output / "chart.tif";
    cases::write_chart (file);
    const auto photo = import_source (store, events, file);
    const instance_id target{ 1 };
    auto doc = document_session::open (store, photo);
    auto root = *doc.editor.current ();
    root.working = DT_COLORSPACE_LIN_REC709;
    root.stack = { { target, exposure_settings{ 1 } } };
    doc.editor.apply (cases::valid (root));
    _check (doc.save (store, events));
    darkroom room (app, store, events, workers);
    const std::array defs{ panel_definition{ "exposure", "exposure",
                                             _probe } };
    room.set_panels (defs);
    _check (room.open (photo));
    const auto ready = [&] { return !room.busy () && room.error ().empty (); };
    _wait (ready);
    auto *canvas = room.canvas ();
    gtk_test_widget_wait_for_draw (canvas);
    _wait (ready);
    const int scale = gtk_widget_get_scale_factor (canvas);
    const double w = gtk_widget_get_width (canvas),
                 h = gtk_widget_get_height (canvas);
    const auto check_fit = [&] (double border)
      {
        _check (
            std::abs (canvas_mapping (canvas)->scale
                      - std::min ((w - 2 * border) / 5, (h - 2 * border) / 3))
            < 1e-8);
      };
    check_fit (10);
    configure_canvas (canvas, { .margin = 0 });
    check_fit (0);
    set_assessment (canvas, true);
    check_fit (std::floor (.2 * std::min (w, h)));
    set_assessment (canvas, false);
    for (double level : { .5, 1., 2., 4., 8., 16. })
      {
        set_magnification (canvas, { zoom_mode::fixed, level });
        _wait (ready);
        const auto map = canvas_mapping (canvas).value ();
        _check (std::abs (map.scale * map.grid.scale * scale - level) < 1e-7);
        _check (map.grid.scale == std::min (level, 1.));
        if (level == 1.)
          {
            _check (
                std::abs ((map.forward ({ 1, 0 }).x - map.forward ({ 0, 0 }).x)
                              * scale
                          - 1)
                < 1e-7);
            _check (std::round (map.origin.x * scale) == map.origin.x * scale);
          }
      }
    fit_canvas (canvas);
    _wait (ready);
    _check (room.panels ()->focus (target));
    auto *row = room.panels ()->control (target);
    gtk_test_widget_wait_for_draw (row);
    auto &test = present (gtk::attached<panel> (row));
    std::vector<picked_colors> readings;
    unsigned prepared = 0;
    const auto arm = [&] (unsigned control)
      {
        test.context.pick_area ({ test.controls.at (control), target,
                                  measurement_space::working, false,
                                  sample_extent::area, true },
                                [&]
                                  {
                                    ++prepared;
                                    return [&] (const picked_colors &v)
                                      { readings.push_back (v); };
                                  });
      };
    // the 3x2 preview rounds both edges of the 5x3 original outwards
    set_magnification (canvas, { zoom_mode::fixed, .5 });
    _wait (ready);
    _check (canvas_mapping (canvas)->bounds == pixel_rect{ 0, 0, 3, 2 });
    auto *samples = room.color_picker ();
    auto *add = cases::picker_widget (samples, "add sample");
    auto *label = GTK_LABEL (gtk_widget_get_prev_sibling (add));
    arm (0);
    _wait (ready);
    _check (readings.size () == 1);
    _check (gtk_widget_get_sensitive (add));
    // the same inset on the rounded preview covers two delivered samples
    const auto &codes = room.panel_frame ()->scope->codes;
    const auto code = [&] (int c)
      { return std::lround (127.5 * (codes (0, 0, c) + codes (1, 0, c))); };
    _check (gtk_label_get_text (label)
            == std::format ("{}   {}   {}", code (0), code (1), code (2)));
    const auto first = readings.front ();
    // [0,4) by [0,2) covers the eight samples at top left
    for (int c = 0; c < 3; ++c)
      {
        double mean = 0;
        for (auto i : { 0, 1, 2, 3, 5, 6, 7, 8 })
          mean += cases::chart[i][c] / 8;
        _check (std::abs (first.input.mean[c] - mean) < 1e-5);
        _check (std::abs (present (first.output).mean[c] - 2 * mean) < 1e-5);
      }
    std::binary_semaphore entered (0), release (0);
    const auto hold = [&]
      {
        (void)workers.submit (
            [&] (std::stop_token)
              {
                entered.release ();
                release.acquire ();
                return 0;
              });
        entered.acquire ();
      };
    set_magnification (canvas, { zoom_mode::fixed, 1 });
    _wait (ready);
    hold ();
    arm (1);
    const auto proof = bind_target (
        { DT_COLORSPACE_SRGB, "", DT_INTENT_PERCEPTUAL, 0, 203 });
    room.set_proof (proof);
    zoom_canvas (room.canvas (), { 50, 50 }, 1.5);
    _check (room.busy ());
    release.release ();
    _wait (ready);
    _check (readings.size () == 2
            && readings.back ().input.mean == first.input.mean);
    fit_canvas (canvas);
    gtk_window_set_title (room.window (), "dt-inspect");
    gtk_test_widget_wait_for_draw (canvas);
    _wait (ready);
    const auto move = [&] (point_in<space::shown> sample)
      {
        const auto at = canvas_mapping (canvas)->forward (sample);
        const graphene_point_t from{ float (at.x), float (at.y) };
        graphene_point_t to{};
        _check (gtk_widget_compute_point (canvas, GTK_WIDGET (room.window ()),
                                          &from, &to));
        return std::format ("mousemove --window %1 {} {} ", int (to.x * scale),
                            int (to.y * scale));
      };
    const auto send = [] (const std::string &commands)
      {
        int status;
        _check (g_spawn_command_line_sync (commands.c_str (), nullptr, nullptr,
                                           &status, nullptr)
                && !status);
      };
    const std::string focus
        = "xdotool search --onlyvisible --name ^dt-inspect$ "
          "windowraise windowfocus --sync ";
    const auto screen = canvas_mapping (canvas).value ();
    const auto margin = screen.reverse ({ 2., 2. });
    const auto prepared_before = prepared;
    // a press in the margin must not extend the remembered area
    send (focus + move (margin) + "mousedown 1 mouseup 1");
    for (const auto &[key, modifier] :
         std::array{ std::pair{ "ctrl", GDK_CONTROL_MASK },
                     std::pair{ "shift", GDK_SHIFT_MASK } })
      {
        const auto count = readings.size ();
        send (focus + move ({ 1., 1. }) + "mousedown 1 " + move ({ 3., 1.25 })
              + "keydown " + key + " mouseup 1 keyup " + key);
        _wait ([&] { return readings.size () > count && ready (); });
        _check (readings.back ().modifiers == modifier);
        _check (readings.back ().input.mean
                == std::array<float, 3>{ 0, .5, .5 });
        // resize from just inside the left handle. a fresh box here
        // would sample red alone, omitting green and blue
        send (focus + move ({ 1. + 3. / screen.scale, 1. }) + "mousedown 1 "
              + move ({ 0., 1. }) + "mouseup 1");
        _wait ([&] { return readings.size () == count + 2 && ready (); });
        for (float channel : readings.back ().input.mean)
          _check (std::abs (channel - 1.f / 3) < 1e-5);
      }
    _check (prepared == prepared_before + 4);
    // a pending proof refresh must not discard the selection
    const auto count_before_proof = readings.size ();
    hold ();
    room.set_proof ({});
    send (focus + move ({ 1., 1. }) + "mousedown 1 " + move ({ 3., 1. })
          + "keydown ctrl mouseup 1 keyup ctrl");
    gtk_test_widget_wait_for_draw (canvas);
    release.release ();
    _wait (ready);
    _check (readings.size () == count_before_proof + 1);
    _check (readings.back ().modifiers == GDK_CONTROL_MASK);
    room.set_proof (proof);
    _wait (ready);
    const auto count_before_cancel = readings.size ();
    hold ();
    arm (0);
    _check (room.key (GDK_KEY_Escape, {}));
    release.release ();
    _wait (ready);
    _check (readings.size () == count_before_cancel);
    _check (!gtk_widget_get_sensitive (add));
    hold ();
    arm (1);
    _check (room.open (photo));
    release.release ();
    _wait (ready);
    _check (readings.size () == count_before_cancel);
    const auto accepted = room.current ()->document.editor.current ();
    auto *button = cases::picker_widget (samples, "pick color from image");
    g_signal_emit_by_name (button, "clicked");
    _wait (ready);
    const auto sampled = std::string (gtk_label_get_text (label));
    _check (!sampled.empty () && gtk_widget_get_sensitive (add));
    g_signal_emit_by_name (add, "clicked");
    _wait (ready);
    room.set_warnings (gamut_warning{}, raw_warning{});
    room.set_peaking (true);
    _wait (ready);
    _check (room.view ()->accepted ()->frame->warnings.has_value ());
    _check (sampled == gtk_label_get_text (label));
    _check (accepted == room.current ()->document.editor.current ());
    room.set_peaking (false);
    room.set_warnings ({}, {});
    _wait (ready);
    _check (!room.view ()->accepted ()->frame->warnings);
    _check (sampled == gtk_label_get_text (label));
    const auto value
        = [&] { return std::string (gtk_label_get_text (label)); };
    send (focus + move ({ 1., 1. }) + "keydown ctrl click 1 keyup ctrl");
    _wait ([&] { return ready () && value () != sampled; });
    const auto area = value ();
    _check (room.key (GDK_KEY_Escape, {}));
    _check (gtk_widget_get_sensitive (add));
    send (focus + move ({ 0., 1. }) + "mousedown 1");
    _wait ([&] { return ready () && value () != area; });
    // releasing an already measured selection must leave Add available
    hold ();
    send (focus + "mouseup 1");
    gtk_test_widget_wait_for_draw (canvas);
    _check (gtk_widget_get_sensitive (add));
    release.release ();
    _wait (ready);
    auto *marks = cases::sample_marks (samples);
    gtk_check_button_set_active (marks, false);
    send (focus + move ({ 2., 1. }) + "click 3");
    _wait ([&] { return ready () && value () == area; });
    gtk_check_button_set_active (marks, true);
    // the saved point takes precedence over resetting the box
    send (focus + move ({ 2., 1. }) + "click 3");
    _wait ([&] { return ready () && value () == sampled; });
    _check (room.key (GDK_KEY_Escape, {}));
    room.take_snapshot ();
    const auto image = room.current ();
    auto &edits = image->document.editor;
    _check (image->actions.send (
                edits.id (), set_exposure{ target, exposure_field::ev, -1 })
            == action_result::changed);
    _wait (ready);
    const auto darker = edits.current ();
    auto *bar = gtk_widget_get_first_child (room.snapshots ());
    auto *saved
        = gtk_widget_get_first_child (gtk_widget_get_next_sibling (bar));
    auto *split = gtk_widget_get_first_child (saved);
    auto *restore
        = gtk_widget_get_next_sibling (gtk_widget_get_next_sibling (split));
    g_signal_emit_by_name (split, "clicked");
    _wait (ready);
    gtk_test_widget_wait_for_draw (room.canvas ());
    g_signal_emit_by_name (gtk_widget_get_last_child (bar), "clicked");
    auto *side
        = gtk_widget_get_next_sibling (gtk_widget_get_first_child (bar));
    gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (side), true);
    gtk_test_widget_wait_for_draw (room.canvas ());
    _check (edits.current () == darker);
    const auto count = edits.revisions ().size ();
    g_signal_emit_by_name (restore, "clicked");
    _wait (ready);
    _check (*edits.current () == *accepted
            && edits.revisions ().size () == count + 1);
    room.history (false);
    _wait (ready);
    _check (edits.current () == darker);
    _check (room.key (GDK_KEY_Escape, {}));
    room.toggle_second ();
    _wait (ready);
    auto *other = room.canvas (true);
    gtk_test_widget_wait_for_draw (other);
    const auto second = room.view (true);
    const auto unframed = canvas_mapping (other)->scale;
    room.assess_second (true);
    _check (canvas_mapping (other)->scale < unframed);
    set_magnification (other, { zoom_mode::fixed, 2 });
    _wait (ready);
    room.toggle_pin ();
    _check (room.pinned ());
    const auto next = paths.output / "turned.tif";
    cases::write_chart (next, 6);
    const auto turned = import_source (store, events, next);
    _check (room.open (turned));
    _wait (ready);
    const auto alternate = room.current ();
    _check (alternate != image && room.view (true) == second);
    _check (second->accepted ()->request->closure.root == darker);
    _check (canvas_magnification (other).scale == 2);
    room.set_proof ({});
    _wait (ready);
    _check (!second->accepted ()->frame->display->proof);
    room.set_proof (proof);
    room.set_warnings (gamut_warning{}, raw_warning{});
    room.set_peaking (true);
    _wait (ready);
    _check (second->accepted ()->frame->display->proof == proof
            && !second->accepted ()->frame->warnings);
    _check (room.view ()->accepted ()->frame->warnings.has_value ());
    room.add_exposure ();
    _wait (ready);
    _check (second->accepted ()->request->closure.root == darker);
    room.toggle_pin ();
    _wait (ready);
    _check (!room.pinned () && room.view (true) != second);
    _check (room.view (true)->accepted ()->request->closure.root
            == alternate->document.editor.current ());
    _check (canvas_magnification (other).scale == 2);
    room.toggle_second ();

    const auto copy = duplicate_version (store, events, turned, false);
    const auto preview = duplicate_version (store, events, turned, false);
    const auto path = paths.output / "look.cube";
    std::ofstream (path) << "LUT_3D_SIZE 2\n0 0 0\n1 0 0\n0 1 0\n1 1 0\n0 0 "
                            "1\n1 0 1\n0 1 1\n1 1 1\n";
    const auto table = ops::read_lut3d (path);
    _check (std::filesystem::remove (path));
    const auto asset = alternate->document.own (table.cube);
    const ops::lut3d_settings lut{ .cube = asset,
                                   .level = table.level,
                                   .filepath = "look.cube" };
    const instance_id id{ 42 };
    auto &editor = alternate->document.editor;
    _check (alternate->actions.send (editor.id (),
                                     add_default{ { id, lut, false } })
            == action_result::changed);
    _wait (ready);
    room.take_snapshot ();
    const auto disabled = editor.current ();
    _check (alternate->actions.send (editor.id (), set_enabled{ id, true })
            == action_result::changed);
    _wait (ready);
    _check (alternate->actions.send (
                editor.id (), add_default{ { instance_id{ 43 },
                                             ops::watermark_settings{} } })
            == action_result::changed);
    _wait (ready);
    const auto variables
        = room.view ()->accepted ()->request->options.variables;
    _check (variables && variables->id == turned);
    room.take_snapshot ();
    auto *active
        = gtk_widget_get_last_child (gtk_widget_get_next_sibling (bar));
    auto *inactive = gtk_widget_get_prev_sibling (active);
    auto *apply
        = gtk_widget_get_prev_sibling (gtk_widget_get_last_child (inactive));
    auto *compare
        = gtk_widget_get_next_sibling (gtk_widget_get_first_child (active));

    _check (room.open (copy));
    _wait (ready);
    const auto restored = room.current ();
    _check (!restored->document.resources.assets.contains (asset));
    g_signal_emit_by_name (apply, "clicked");
    _wait (ready);
    _check (*restored->document.editor.current () == *disabled);
    _check (restored->document.resources.assets.contains (asset));
    _check (room.save ());
    _wait (ready);
    _check (read_document (store, copy).resources.assets.at (asset)
            == table.cube);
    _check (restored->actions.send (restored->document.editor.id (),
                                    set_enabled{ id, true })
            == action_result::changed);
    _wait (ready);
    _check (
        room.view ()->accepted ()->request->closure.resources.assets.contains (
            asset));

    _check (room.open (preview));
    _wait (ready);
    const auto &untouched = room.current ()->document;
    const auto before = untouched.editor.current ();
    const auto revisions = untouched.editor.revisions ().size ();
    _check (!untouched.resources.assets.contains (asset));
    g_signal_emit_by_name (compare, "clicked");
    _wait ([&] { return !room.busy (); });
    if (!room.error ().empty ())
      g_error ("snapshot comparison failed %s", room.error ().c_str ());
    const auto &reference = room.view (true)->accepted ()->request->closure;
    _check (room.view (true)->accepted ()->request->options.variables
            == variables);
    _check (reference.root == editor.current ()
            && reference.resources.assets.contains (asset));
    _check (untouched.editor.current () == before
            && untouched.editor.revisions ().size () == revisions);
    room.toggle_pin ();
    _check (room.pinned ());
    _check (room.open (photo));
    _wait (ready);
    room.set_proof ({});
    _wait (ready);
    _check (room.view (true)->accepted ()->request->options.variables
            == variables);
    room.toggle_pin ();
    _wait (ready);
    room.toggle_second ();
    g_signal_emit_by_name (apply, "clicked");
    _wait (ready);
    const auto &destination = room.current ()->document;
    const auto &item
        = cases::step<ops::lut3d_settings> (*destination.editor.current ());
    _check (!item.enabled && item.params == lut);
    _check (destination.resources.assets.at (asset) == table.cube);
  }
  g_object_unref (app);
}
