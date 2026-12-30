/*
    This file is part of darktable,
    Copyright (C) 2016-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/ashift/fit.h"
#include "tests/unit/FRAME_PROJECTION/frame.h"
#include "tests/unit/OP_crop/labels.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/gtk_ffi.hpp"
#include "ui/libs/modulegroups.hpp"

#include <fstream>

using namespace dt;
using cases::check;
using namespace dt::ops;

static void
_wait (auto ready, std::source_location at = std::source_location::current ())
{
  const auto deadline = g_get_monotonic_time () + 5 * G_TIME_SPAN_SECOND;
  while (!ready () && g_get_monotonic_time () < deadline)
    {
      while (g_main_context_iteration (nullptr, false))
        {
        }
      g_usleep (1000);
    }
  check (ready (), at);
}

static void
_send (const std::string &keys)
{
  int status;
  const auto command = "xdotool " + keys;
  check (g_spawn_command_line_sync (command.c_str (), nullptr, nullptr,
                                    &status, nullptr)
         && status == 0);
}

int
main ()
{
  cases::profile profile;
  gtk_init ();
  g_log_set_writer_func (cases::popup_log, nullptr, nullptr);
  g_object_set (gtk_settings_get_default (), "gtk-enable-animations", false,
                nullptr);
  const auto source = profile.output / "photo.ppm";
  std::ofstream (source, std::ios::binary) << "P6\n320 180\n255\n"
                                           << std::string (320 * 180 * 3, 64);
  edit_events events;
  catalog_store store (profile.database);
  const auto version = import_source (store, events, source);
  auto image = std::make_shared<bound_image> (store, version, events);
  auto &editor = image->document.editor;
  auto &actions = image->actions;
  constexpr instance_id id{ 1 };
  const auto current = [&]
    { return editor.current ()->stack.at (0).params.as<ashift_settings> (); };
  check (
      actions.send (editor.id (), add_instance{ { id, defaults ("ashift") } })
      == action_result::changed);
  auto *window = GTK_WINDOW (gtk_window_new ());
  gtk_window_set_title (window, "dt-ashift");
  gtk_window_set_default_size (window, 360, 730);
  auto *host = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  gtk_window_set_child (window, GTK_WIDGET (host));
  {
    const auto &resources = image->document.resources;
    auto original = std::make_shared<decoded_image> (
        decode_original (*editor.current (), resources));
    canvas_tool tool;
    panel_stack panels (host, store, image, events, {}, 0, editor_panels (),
                        {}, {}, {}, original,
                        [&] (canvas_tool claim)
                          {
                            tool = std::move (claim);
                            return std::shared_ptr<canvas_claim>{};
                          });
    gtk_window_present (window);
    check (panels.focus (id));
    auto *rotation = panels.control (id);
    gtk_test_widget_wait_for_draw (rotation);
    _send ("search --onlyvisible --name ^dt-ashift$ windowfocus --sync");
    _wait ([&] { return gtk_window_is_active (window); });
    const auto enter = [&] (GtkWidget *field, const std::string &keys)
      {
        check (gtk_widget_grab_focus (bauhaus::track (field)));
        _send ("key Return");
        _wait ([&] { return editor.dragging ().has_value (); });
        _send ("key " + keys);
        _wait ([&] { return !editor.dragging (); });
      };
    enter (rotation, "5 Return");
    check (current ().rotation == 5 && current ().cl > 0 && current ().ct > 0);
    const auto accepted = editor.current ();
    const auto frame = [&] (render_options options = {})
      {
        const auto edit = editor.current ();
        options.region = photo_bounds (*edit, *original, options);
        const auto request = capture_request (edit, resources, options);
        return canvas_frame{ { options.region, {}, { 0, 0 }, 1 },
                             cases::preview_view (request, *original),
                             original };
      };
    const auto focused = [&]
      {
        render_options options{};
        tool.view (options);
        const auto shown = frame (options);
        const auto area = shown.map.bounds;
        check (area.width > 320 && area.height > 180);
        return shown;
      };
    const auto alpha = [&] (const canvas_frame &frame, int x, int y)
      {
        const auto area = frame.map.bounds;
        auto *snapshot = gtk_snapshot_new ();
        tool.overlay (snapshot, frame);
        auto *node = gtk_snapshot_free_to_node (snapshot);
        check (node);
        auto *surface = cairo_image_surface_create (CAIRO_FORMAT_A8,
                                                    area.width, area.height);
        auto *cr = cairo_create (surface);
        gsk_render_node_draw (node, cr);
        cairo_surface_flush (surface);
        const auto sample = cairo_image_surface_get_data (
            surface)[y * cairo_image_surface_get_stride (surface) + x];
        cairo_destroy (cr);
        cairo_surface_destroy (surface);
        gsk_render_node_unref (node);
        return sample;
      };
    const auto full = focused ();
    check (
        alpha (full, 0, full.map.bounds.height / 2) > 180
        && alpha (full, full.map.bounds.width / 2, full.map.bounds.height / 2)
               == 0);
    check (editor.current () == accepted);
    check (gtk_widget_grab_focus (bauhaus::track (rotation)));
    _send ("key alt+bracketleft");
    _wait ([&] { return current ().rotation == 5.1f; });
    check (actions.send (editor.id (), undo{}) == action_result::changed
           && editor.current () == accepted);
    enter (rotation, "9 Escape");
    check (editor.current () == accepted);
    save_preset (store, "turn",
                 { current (), { "rotation", "cl", "cr", "ct", "cb" } });
    check (panels.reset (id) && current () == ashift_settings{});
    auto named = *accepted;
    named.stack.front ().name = "turn";
    check (panels.preset (id, "turn") && *editor.current () == named);
    auto *crop = panels.field (id, "cropmode");
    gtk_drop_down_set_selected (GTK_DROP_DOWN (crop), 0);
    check (current ().cropmode == ashift_crop::off && current ().cl == 0);
    auto *section = gtk_widget_get_next_sibling (
        gtk_widget_get_next_sibling (gtk_widget_get_next_sibling (crop)));
    check (GTK_IS_EXPANDER (section));
    gtk_expander_set_expanded (GTK_EXPANDER (section), true);
    gtk_drop_down_set_selected (GTK_DROP_DOWN (panels.field (id, "mode")), 1);
    _wait ([&]
             { return gtk_widget_get_mapped (panels.field (id, "aspect")); });
    gtk_drop_down_set_selected (GTK_DROP_DOWN (crop), 2);
    const auto stationary = editor.current ();
    const auto edges = focused ();
    const auto x
        = int ((current ().cl + current ().cr) * .5 * edges.map.bounds.width);
    const auto y
        = int ((current ().ct + current ().cb) * .5 * edges.map.bounds.height);
    const pointer_sample down{ double (x), double (y) },
        to{ double (x + 12), double (y) };
    for (bool cancel : { true, false })
      {
        check (alpha (edges, x + 12, y + 16) == 0);
        check (tool.drag (drag_phase::begin, down, edges));
        check (tool.drag (drag_phase::update, to, edges));
        check (alpha (edges, x + 12, y + 16) > 0);
        check (editor.current () == stationary);
        check (tool.drag (cancel ? drag_phase::cancel : drag_phase::end, to,
                          edges));
        if (!cancel)
          {
            check (editor.current () != stationary);
            const auto &saved
                = stationary->stack.front ().params.as<ashift_settings> ();
            const auto dy
                = .5 * (current ().ct + current ().cb - saved.ct - saved.cb);
            // ashift.c:4581 backprojects the drag in normalized coordinates
            check (std::abs (dy
                             + std::sin (5 * G_PI / 180) * 12
                                   / edges.map.bounds.width)
                   < 1e-6);
            check (actions.send (editor.id (), undo{})
                   == action_result::changed);
          }
        check (editor.current () == stationary);
      }
    enter (panels.field (id, "lensshift_v"), "2 Return");
    check (current ().lensshift_v == 2);
    const auto before = editor.current ();
    const auto count = editor.revisions ().size ();
    check (current ().cropmode == ashift_crop::original
           && current ().cr - current ().cl < 1);
    enter (rotation, "9 0 Return");
    check (editor.revisions ().size () == count);
    check (gtk_widget_get_visible (
        gtk_widget_get_last_child (gtk_widget_get_parent (rotation))));
    check (editor.current () == before && current ().rotation == 5);
    check (image->document.save (store, events));
    check (*document_session::open (store, version).editor.current ()
           == *editor.current ());
    check (panels.reset (id));
    auto *grid
        = gtk_widget_get_next_sibling (gtk_widget_get_next_sibling (crop));
    auto *line = gtk_grid_get_child_at (GTK_GRID (grid), 1, 0);
    g_signal_emit_by_name (line, "clicked");
    auto picture = frame ();
    const cases::labels other (320, 180);
    const auto request = other.request (other.photo ({ { id, current () } }));
    const canvas_frame different{
      picture.map, cases::preview_view (request, other.image),
      std::make_shared<decoded_image> (other.image)
    };
    check (request->closure.root->source != editor.current ()->source
           && !tool.drag (drag_phase::begin, { 20, 30 }, different));
    check (tool.drag (drag_phase::begin, { 20, 30 }, picture));
    check (tool.drag (drag_phase::end, { 190, 40 }, picture));
    check (current ().lines.size () == 1
           && current ().lines[0].coordinates == control_space::original
           && std::abs (current ().lines[0].x1 - .0625f) < 1e-6f);
    const auto saved = editor.current ();
    check (tool.drag (drag_phase::begin, { 20, 30 }, picture));
    check (tool.drag (drag_phase::cancel, { 60, 80 }, picture));
    check (editor.current () == saved);
    auto *quad = gtk_grid_get_child_at (GTK_GRID (grid), 2, 0);
    g_signal_emit_by_name (quad, "clicked");
    check (tool.drag (drag_phase::begin, { 64, 36 }, picture));
    check (tool.drag (drag_phase::end, { 80, 36 }, picture));
    check (current ().quad.size () == 2
           && current ().quad[0].coordinates == control_space::original
           && std::abs (current ().quad[0].x1 - .25f) < 1e-6f);
    check (panels.reset (id));
    picture = frame ();
    check (tool.secondary_drag (
        drag_phase::begin,
        { .x = 20, .y = 30, .button = GDK_BUTTON_SECONDARY }, picture));
    check (tool.secondary_drag (
        drag_phase::end, { .x = 120, .y = 40, .button = GDK_BUTTON_SECONDARY },
        picture));
    check (std::abs (current ().rotation + 5.71059) < .001);
    auto hold = gtk::hold (quad);
    check (actions.send (editor.id (), delete_instance{ id })
           == action_result::changed);
    const auto after = editor.current ();
    g_signal_emit_by_name (quad, "clicked");
    check (!tool.drag (drag_phase::begin, { 20, 30 }, picture)
           && editor.current () == after);
  }
  gtk_window_destroy (window);
}
