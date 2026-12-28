/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/colorzones/panel.hpp"
#include "ops/colorzones/settings.h"
#include "tests/unit/support/profile.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/desktop/theme.h"
#include "ui/gui/settings.hpp"
#include "ui/panels/operation_gui.hpp"
#include <cmath>
#include <format>

#include <fstream>
#include <source_location>

using namespace dt;
using namespace dt::ops;

static void
_check (bool ok, std::source_location where = std::source_location::current ())
{
  if (!ok)
    g_error ("unexpected color zones state at line %u", where.line ());
}

static void
_input (const std::string &command)
{
  int status;
  _check (g_spawn_command_line_sync (("xdotool " + command).c_str (), nullptr,
                                     nullptr, &status, nullptr)
          && !status);
}

static void
_wait (auto ready,
       std::source_location line = std::source_location::current ())
{
  const auto deadline = g_get_monotonic_time () + 3 * G_TIME_SPAN_SECOND;
  do
    {
      while (g_main_context_iteration (nullptr, false))
        {
        }
      if (ready ())
        return;
      g_usleep (1000);
    }
  while (g_get_monotonic_time () < deadline);
  _check (false, line);
}

int
main ()
{
  cases::profile paths;
  gtk_init ();
  _check (apply_theme (gdk_display_get_default (),
                       { .colors = palette::dark, .icons = true })
              .empty ());
  catalog_store store (paths.database);
  edit_events events;
  const auto file = paths.output / "photo";
  std::ofstream (file) << "photo";
  const auto version = import_source (store, events, file);
  auto doc = document_session::open (store, version);
  auto &editor = doc.editor;
  edit_actions actions (editor, events);
  const instance_id id{ 1 };
  const auto &spec = operation (colorzones_settings::name);
  const auto send = [&] (edit_command command)
    { return actions.send (editor.id (), std::move (command)); };
  send (add_instance{ { id, defaults (spec.name) } });
  const auto initial = editor.current ();
  const auto definition = std::ranges::find (
      editor_panels (), std::string_view (spec.name), &panel_definition::name);
  _check (definition != editor_panels ().end ());
  auto canvas = gtk::hold (image_canvas (
      "image", std::make_shared<render_view> (editor.id (), view_id{ 1 })));
  settings_store preferences (paths.config / "settings");
  panel_context context{
    .editor = editor,
    .actions = actions,
    .events = events,
    .facts = {},
    .take_canvas = [&] (canvas_tool tool)
      { return claim_canvas (canvas.get (), std::move (tool)); },
    .preferences = &preferences
  };
  bool pan = false, editing = false;
  sample_extent extent{};
  std::function<void (const picker_values *, GdkModifierType)> pending;
  auto panel = colorzones_panel (
      context, id,
      { .pick =
            [&] (instance_id which, sample_extent size, bool edit,
                 auto callback)
          {
            _check (which == id);
            editing = edit;
            extent = size;
            pending = std::move (callback);
            return [&] { std::exchange (pending, {}) (nullptr, {}); };
          },
        .force_pan = [&] { return pan; } });
  auto connection = events.subscribe (
      [&] (const edit_event &event)
        {
          if (auto *change = std::get_if<live_edit> (&event))
            panel.refresh (change->root->stack.front ());
        });
  const auto window = gtk::hold (gtk_window_new ());
  gtk_window_set_title (GTK_WINDOW (window.get ()), "dt-zones");
  gtk_window_set_default_size (GTK_WINDOW (window.get ()), 285, -1);
  gtk_window_set_child (GTK_WINDOW (window.get ()), panel.widget);
  gtk_window_present (GTK_WINDOW (window.get ()));
  auto *row = gtk_widget_get_first_child (panel.widget);
  auto *tabs = GTK_NOTEBOOK (gtk_widget_get_first_child (row));
  auto *picker = gtk_widget_get_next_sibling (GTK_WIDGET (tabs));
  auto *create = gtk_widget_get_next_sibling (picker);
  auto *graph = gtk_widget_get_next_sibling (row);
  auto *strip = gtk_widget_get_next_sibling (graph);
  auto *options = gtk_widget_get_next_sibling (strip);
  auto *brush = GTK_CHECK_BUTTON (gtk_widget_get_first_child (options));
  auto *mask = GTK_TOGGLE_BUTTON (gtk_widget_get_last_child (options));
  auto *channel = GTK_DROP_DOWN (field_control (panel, "channel"));
  auto *mode = GTK_DROP_DOWN (field_control (panel, "mode"));
  auto *mix = bauhaus::entry (field_control (panel, "strength"));
  auto *method = GTK_DROP_DOWN (gtk_widget_get_last_child (panel.widget));
  auto settings
      = [&] { return present (context.find<colorzones_settings> (id)); };
  _check (gtk_notebook_get_n_pages (tabs) == 3
          && gtk_notebook_get_current_page (tabs) == 0
          && gtk_drop_down_get_selected (channel) == 2
          && gtk_drop_down_get_selected (mode) == 0
          && gtk_drop_down_get_selected (method) == 1);
  gtk_test_accessible_assert_property (GTK_ACCESSIBLE (graph),
                                       GTK_ACCESSIBLE_PROPERTY_LABEL,
                                       "color zones graph");
  gtk_test_widget_wait_for_draw (graph);
  _input ("search --onlyvisible --name ^dt-zones$ windowfocus --sync");
  const auto move = [&] (double x, double y)
    {
      graphene_point_t from{
        float (5 + x * (gtk_widget_get_width (graph) - 10)),
        float (5 + (1 - y) * (gtk_widget_get_height (graph) - 10))
      },
          to{};
      _check (gtk_widget_compute_point (graph, window.get (), &from, &to));
      const int scale = gtk_widget_get_scale_factor (graph);
      _input (std::format (
          "search --onlyvisible --name ^dt-zones$ mousemove --window %@ {} {}",
          std::lround (to.x * scale), std::lround (to.y * scale)));
    };

  move (.5, .25);
  _input ("keydown ctrl click 1 keyup ctrl");
  _wait (
      [&]
        { return !editor.dragging () && settings ().curves[0].size () == 3; });
  _check (settings ().curves[0][1].y == .5);
  const auto inserted = editor.current ();
  move (.7, .4);
  move (.5, .8);
  _input ("keydown ctrl click 1 keyup ctrl");
  _wait ([&] { return !editor.dragging (); });
  _check (*editor.current () == *inserted);
  send (undo{});
  _check (*editor.current () == *initial);
  pan = true;
  move (.5, .5);
  _input ("click 4");
  _wait ([] { return true; });
  pan = false;
  move (.9, .8);
  _input ("keydown ctrl click 1 keyup ctrl");
  _wait (
      [&]
        { return !editor.dragging () && settings ().curves[0].size () == 3; });
  _check (std::abs (settings ().curves[0].back ().x - (.5 + .4 / 1.1)) < .006
          && settings ().curves[0].back ().y == .5);
  send (undo{});
  panel.reset ();
  move (.25, .5);
  _input ("mousedown 1");
  _wait ([&] { return editor.dragging ().has_value (); });
  move (.25, .7);
  _wait ([&] { return settings ().curves[0].front ().y > .68; });
  _input ("mouseup 1");
  _wait ([&] { return !editor.dragging (); });
  _check (gtk_widget_has_focus (graph));
  const auto dragged = settings ();
  _input ("mousedown 1");
  _wait ([&] { return editor.dragging ().has_value (); });
  move (.25, .1);
  _wait ([&] { return settings () != dragged; });
  _input ("key Escape mouseup 1");
  _wait ([&] { return !editor.dragging (); });
  _check (settings () == dragged);
  move (.25, .7);
  _input ("key Up");
  _wait (
      [&]
        {
          return std::abs (settings ().curves[0][0].y - dragged.curves[0][0].y
                           - .001)
                 < 1e-6;
        });
  _input ("click 5");
  _wait (
      [&]
        {
          return std::abs (settings ().curves[0][0].y - dragged.curves[0][0].y)
                 < 1e-6;
        });
  _input ("keydown ctrl click 3 keyup ctrl");
  _wait ([&] { return settings ().curves[0][0].y == .5; });
  send (undo{});
  _input ("click 3");
  _wait ([&] { return settings ().curves[0].size () == 1; });
  send (undo{});
  _input ("click --repeat 2 --delay 90 1");
  _wait ([&] { return settings ().curves[0] == settings ().neutral (); });
  send (undo{});
  _check (std::abs (settings ().curves[0][0].y - dragged.curves[0][0].y)
          < 1e-6);
  gtk_notebook_set_current_page (tabs, 1);
  gtk_drop_down_set_selected (method, 2);
  _check (settings ().methods[1] == interpolation::monotone_hermite
          && settings ().methods[0] == interpolation::catmull_rom);
  gtk_check_button_set_active (brush, true);
  move (.75, .5);
  _input ("mousedown 1");
  _wait ([&] { return editor.dragging ().has_value (); });
  move (.75, .34);
  _wait ([&] { return settings ().curves[1].back ().y < .36; });
  _input ("mouseup 1");
  _wait ([&] { return !editor.dragging (); });
  _check (std::abs (settings ().curves[0][0].y - dragged.curves[0][0].y) < 1e-6
          && settings ().curves[1].front ().y > .49);
  const auto edited = editor.current ();
  const auto shown = [&]
    {
      render_options o{};
      adjust_view (canvas.get (), o);
      return o.view;
    };
  gtk_toggle_button_set_active (mask, true);
  _check (shown ()
          == view_of<colorzones_settings> (
              id, colorzones_view{ zone_axis::chroma }));
  gtk_notebook_set_current_page (tabs, 2);
  _check (
      shown ()
      == view_of<colorzones_settings> (id, colorzones_view{ zone_axis::hue }));
  _check (editor.current () == edited
          && canvas_key (canvas.get (), GDK_KEY_Escape, {}) && !shown ());
  gtk_drop_down_set_selected (mode, 1);
  gtk_spin_button_set_value (mix, -150);
  const auto modified = settings ();
  _check (modified.strength == -150 && modified.mode == zone_mode::strong);
  gtk_drop_down_set_selected (channel, 0);
  _check (settings ()
          == colorzones_settings{ .channel = zone_axis::lightness });
  send (undo{});
  _check (settings () == modified);

  const picker_values values{ { 50, 20, .4f },
                              { 25, 10, .3f },
                              { 75, 30, .6f } };
  g_signal_emit_by_name (picker, "clicked");
  _check (!editing && extent == sample_extent::point && pending);
  pending (&values, {});
  const auto previous = pending;
  _check (settings () == modified);
  g_signal_emit_by_name (create, "clicked");
  _check (editing && extent == sample_extent::area && pending);
  previous (&values, GDK_SHIFT_MASK);
  _check (settings () == modified);
  pending (&values, GDK_CONTROL_MASK);
  _check (settings ().curves[2].size () == 7
          && settings ().curves[2][3].y > .69
          && settings ().curves[1] == modified.curves[1]);
  _check (doc.save (store, events));
  _check (*document_session::open (store, version).editor.current ()
          == *editor.current ());
  send (undo{});
  _check (settings () == modified);
  send (replace_settings{ id, defaults (spec.name) });
  panel.reset ();
  _check (!gtk_check_button_get_active (brush)
          && settings () == colorzones_settings{});
  for (const auto &choice : spec.presets)
    {
      const auto expected = preset (spec.name, choice);
      send (replace_settings{ id, expected });
      _check (editor.current ()->stack.front ().params == expected
              && doc.save (store, events));
      _check (*document_session::open (store, version).editor.current ()
              == *editor.current ());
      send (undo{});
      _check (settings () == colorzones_settings{});
    }
  auto histogram = std::make_shared<std::uint32_t[]> (4 * scope_counts::bins);
  histogram[4 * 128 + 2] = 50;
  const scope_counts counts{ 1, histogram };
  panel.input_histogram (&counts);
  gtk_test_widget_wait_for_draw (graph);
  g_signal_emit_by_name (create, "clicked");
  auto late = pending;
  panel.unbind ();
  _check (!pending);
  late (&values, GDK_SHIFT_MASK);
  panel.input_histogram (nullptr);
  _check (settings () == colorzones_settings{});
  gtk_window_destroy (GTK_WINDOW (window.get ()));
}
