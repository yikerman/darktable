/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/crop/settings.h"
#include "ops/liquify/settings.h"
#include "tests/unit/FRAME_PROJECTION/frame.h"
#include "tests/unit/OP_crop/labels.h"
#include "tests/unit/support/profile.h"
#include "ui/gtk_ffi.hpp"
#include "ui/libs/modulegroups.hpp"

using namespace dt;
using cases::check;
using ops::liquify_settings;

int
main ()
{
  cases::profile paths;
  gtk_init ();
  catalog_store store (paths.database);
  const cases::labels photo (128, 96);
  constexpr instance_id id{ 1 };
  const auto initial = cases::valid (
      photo.photo ({ { id, liquify_settings{} },
                     { { 2 }, crop_settings{ .25f, .25f, .75f, .75f } } }));
  edit_events events;
  edit_session editor (initial);
  edit_actions actions (editor, events);
  const auto original = std::make_shared<const decoded_image> (photo.image);
  const auto canvas = gtk::hold (image_canvas (
      "test", std::make_shared<render_view> (editor.id (), view_id{ 1 }),
      original));
  canvas_tool callbacks;
  panel_context context{ .editor = editor,
                         .actions = actions,
                         .events = events,
                         .facts = {},
                         .original = original,
                         .take_canvas = [&] (canvas_tool t)
                           {
                             callbacks = t;
                             return claim_canvas (canvas.get (),
                                                  std::move (t));
                           } };
  const auto definitions = editor_panels ();
  const auto &def = *std::ranges::find (
      definitions, std::string_view ("liquify"), &panel_definition::name);
  auto panel = def.build (context, id);
  const auto body = gtk::hold (panel.widget);
  std::array<GtkWidget *, 4> tools{ panel.primary };
  for (int i = 1; i < 4; ++i)
    tools[i] = gtk_widget_get_next_sibling (tools[i - 1]);
  gtk_test_accessible_assert_property (
      GTK_ACCESSIBLE (tools[0]), GTK_ACCESSIBLE_PROPERTY_LABEL, "draw points");
  const auto active = [&] (int n)
    {
      for (int i = 0; i < 4; ++i)
        check (
            bool (gtk_toggle_button_get_active (GTK_TOGGLE_BUTTON (tools[i])))
            == (n == i));
    };
  const auto click = [&] (int i)
    {
      g_signal_emit_by_name (tools[i], "clicked");
      active (i);
    };
  const auto saved
      = [&] { return context.find<liquify_settings> (id)->nodes; };
  active (-1);
  click (0);
  render_options options{};
  callbacks.view (options);
  check (!options.unframed.contains (id) && options.unframed.contains ({ 2 }));
  const auto frame
      = cases::preview_view (photo.request (*initial, options), *original);
  const canvas_frame shown{ { { 0, 0, 128, 96 }, {}, { 0, 0 }, 4 },
                            frame,
                            original };
  // sample (32,48) is half a native pixel inside its cell on each axis
  const pointer_sample at{ 130, 194 }, to{ 182, 212 };
  callbacks.hover (at, shown);
  click (3);
  check (editor.current () == initial);
  click (0);
  callbacks.hover (at, shown);
  callbacks.secondary (at, shown);
  active (3);
  check (editor.current () == initial);
  click (1);
  check (callbacks.drag (drag_phase::begin, at, shown));
  callbacks.drag (drag_phase::end, at, shown);
  callbacks.hover (to, shown);
  check (callbacks.key (tool_key::cancel));
  active (3);
  check (editor.current () == initial);
  click (0);
  check (callbacks.drag (drag_phase::begin, at, shown));
  callbacks.drag (drag_phase::update, to, shown);
  callbacks.drag (drag_phase::cancel, to, shown);
  active (3);
  check (editor.current () == initial);
  click (0);
  for (const auto mod : { 0, int (GDK_SHIFT_MASK), int (GDK_CONTROL_MASK) })
    {
      auto wheel = at;
      wheel.modifiers = GdkModifierType (mod);
      check (callbacks.scroll (wheel, 0, -1, shown));
    }
  check (callbacks.drag (drag_phase::begin, at, shown));
  callbacks.drag (drag_phase::update, to, shown);
  callbacks.drag (drag_phase::end, to, shown);
  active (3);
  check (saved ().size () == 1 && editor.revisions ().size () == 2);
  check (saved ()[0].point == ops::warp_point{ .25f, .375f });
  check (saved ()[0].strength == ops::warp_point{ 52.f / 512, 18.f / 512 });
  // zoom a rounded preview grid until a half-sample error misses the knot
  options.grid = { .4 };
  const auto reduced = cases::preview_view (
      photo.request (*editor.current (), options), *original);
  const canvas_frame zoomed{
    { { 0, 0, 52, 39 }, options.grid, { -600, -900 }, 50 }, reduced, original
  };
  const pointer_sample knot{ 32.5 * 20 - 600, 48.5 * 20 - 900 };
  auto *snapshot = gtk_snapshot_new ();
  callbacks.overlay (snapshot, zoomed);
  g_autoptr (GskRenderNode) node = gtk_snapshot_free_to_node (snapshot);
  check (node);
  auto *surface = cairo_image_surface_create (CAIRO_FORMAT_A8, 1, 1);
  auto *cr = cairo_create (surface);
  cairo_translate (cr, -knot.x, -knot.y);
  gsk_render_node_draw (node, cr);
  cairo_surface_flush (surface);
  check (*cairo_image_surface_get_data (surface) > 180);
  cairo_destroy (cr);
  cairo_surface_destroy (surface);
  check (callbacks.drag (drag_phase::begin, knot, zoomed));
  callbacks.drag (drag_phase::cancel, knot, zoomed);
  auto cycle = to;
  cycle.modifiers = GDK_CONTROL_MASK;
  for (const auto mode : { ops::warp_mode::grow, ops::warp_mode::shrink,
                           ops::warp_mode::linear })
    {
      check (callbacks.drag (drag_phase::begin, cycle, shown));
      callbacks.drag (drag_phase::end, cycle, shown);
      check (saved ()[0].mode == mode);
    }
  check (!callbacks.drag (drag_phase::begin, { 10, 10 }, shown));
  for (int i : { 1, 2 })
    {
      click (i);
      for (const auto q : { at, to })
        {
          callbacks.hover (q, shown);
          check (callbacks.drag (drag_phase::begin, q, shown));
          callbacks.drag (drag_phase::end, q, shown);
        }
      callbacks.secondary (to, shown);
      active (3);
      check (saved ().size () == 1 + 2 * std::size_t (i));
      check (saved ().back ().segment == ops::warp_segment (i));
    }
  const auto expected = editor.current ();
  save_preset (store, "grid",
               { expected->stack.front ().params, { "nodes" } });
  check (actions.send (editor.id (), undo{}) == action_result::changed);
  panel.refresh (editor.current ()->stack.front ());
  check (saved ().size () == 3);
  check (actions.send (editor.id (),
                       replace_settings{ id, def.defaults (context, id) })
         == action_result::changed);
  panel.refresh (editor.current ()->stack.front ());
  panel.reset ();
  check (saved ().empty ());
  active (-1);
  const auto preset = load_preset (store, "liquify", "grid");
  check (*present (apply_preset (*editor.current (), id, preset))
         == *expected);
  click (0);
  callbacks.hover (at, shown);
  panel.unbind ();
  g_signal_emit_by_name (tools[3], "clicked");
  check (!callbacks.drag (drag_phase::begin, at, shown));
  callbacks.secondary (at, shown);
  check (saved ().empty ());
}
