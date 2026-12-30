/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/crop/settings.h"
#include "ops/dither/settings.h"
#include "ops/exposure/settings.h"
#include "ops/flip/settings.h"
#include "ops/liquify/settings.h"
#include "tests/unit/FRAME_PROJECTION/frame.h"
#include "tests/unit/OP_crop/labels.h"
#include "tests/unit/support/profile.h"
#include "ui/gtk_ffi.hpp"
#include "ui/panels/operation_gui.hpp"

#include <print>

using namespace dt;
using cases::check;

namespace
{
using namespace dt::ops;

int
_alpha (const canvas_tool &tool, const canvas_frame &frame, pointer_sample p)
{
  auto *snapshot = gtk_snapshot_new ();
  tool.overlay (snapshot, frame);
  g_autoptr (GskRenderNode) node = gtk_snapshot_free_to_node (snapshot);
  check (node);
  auto *surface = cairo_image_surface_create (CAIRO_FORMAT_A8, 1, 1);
  auto *cr = cairo_create (surface);
  cairo_translate (cr, .5 - p.x, .5 - p.y);
  gsk_render_node_draw (node, cr);
  cairo_surface_flush (surface);
  const int alpha = *cairo_image_surface_get_data (surface);
  cairo_destroy (cr);
  cairo_surface_destroy (surface);
  return alpha;
}

void
_liquify ()
{
  const cases::labels photo (128, 96);
  const auto original = std::make_shared<const decoded_image> (photo.image);
  constexpr instance_id id{ 2 }, flip{ 3 };
  const liquify_settings mark{
    { { .point = { .25f, .375f }, .radius = .125f, .strength = .125f } }
  };
  const instance reverse{ flip, flip_settings{ orientation::horizontal } };
  auto image = photo.photo ({ { id, mark }, reverse });
  edit_events events;
  edit_session editor (cases::valid (image));
  edit_actions actions (editor, events);
  const auto canvas = gtk::hold (image_canvas (
      "test", std::make_shared<render_view> (editor.id (), view_id{ 3 }),
      original));
  canvas_tool tool;
  const panel_context context{ .editor = editor,
                               .actions = actions,
                               .events = events,
                               .facts = {},
                               .original = original,
                               .take_canvas = [&] (canvas_tool t)
                                 {
                                   tool = t;
                                   return claim_canvas (canvas.get (),
                                                        std::move (t));
                                 } };
  const auto def = std::ranges::find (
      editor_panels (), std::string_view ("liquify"), &panel_definition::name);
  auto panel = def->build (context, id);
  const auto widget = gtk::hold (panel.widget);
  const auto select = [&] (int button)
    {
      panel.reset ();
      editor.apply (cases::valid (image));
      panel.refresh (*editor.control (id));
      auto *pick = panel.primary;
      for (int i = 0; i < button; ++i)
        pick = gtk_widget_get_next_sibling (pick);
      g_signal_emit_by_name (pick, "clicked");
    };
  const auto frame = [&] (double scale = 1)
    {
      const auto request
          = photo.request (image, { .region = {}, .grid = { scale } });
      return canvas_frame{
        { request->options.region, request->options.grid, { 0, 0 }, 1 },
        cases::preview_view (request, *original),
        original
      };
    };
  const auto hit = [&] (const canvas_frame &shown, pointer_sample at)
    {
      const auto took = tool.drag (drag_phase::begin, at, shown);
      if (took)
        tool.drag (drag_phase::cancel, at, shown);
      return took;
    };
  const auto place = [&] (const canvas_frame &shown, pointer_sample at)
    {
      const bool took = tool.drag (drag_phase::begin, at, shown);
      if (took)
        tool.drag (drag_phase::end, at, shown);
      return took;
    };
  const pointer_sample left{ 32.5, 48.5 }, right{ 95.5, 48.5 };
  select (3);
  const auto mirrored = frame ();
  const auto alpha = _alpha (tool, mirrored, right);
  const bool reflected = hit (mirrored, right);
  std::println (stderr, "reflected knot alpha {} hit {}", alpha, reflected);
  check (reflected && alpha > 180);
  const pointer_sample radius{ 79.5, 48.5 };
  check (_alpha (tool, mirrored, radius) > 180 && hit (mirrored, radius));
  image.stack = { { { 1 }, dither_settings{} }, { id, mark, false } };
  select (3);
  const auto sampled = frame (.5);
  const auto reduced = _alpha (tool, sampled, { 16.5, 24.5 });
  const auto near = hit (sampled, { 16.5, 17.5 });
  const auto far = hit (sampled, { 16.5, 15.5 });
  std::println (stderr, "sampled knot alpha {} near {} far {}", reduced, near,
                far);
  check (reduced > 180 && near && !far);
  check (_alpha (tool, sampled, { 8.5, 12.5 }) == 0);

  auto stored = mark;
  stored.nodes[0].coordinates = control_space::original;
  image.stack
      = { { flip, flip_settings{ orientation::upright } }, { id, stored } };
  const auto held = frame ();
  image.stack[0] = reverse;
  select (3);
  const auto previous = _alpha (tool, held, left);
  select (0);
  const auto unchanged = editor.current ();
  const auto stale = place (held, left);
  std::println (stderr, "retained original knot alpha {} stale edit {}",
                previous, stale);
  check (previous > 180 && !stale && editor.current () == unchanged);
  for (bool first : { true, false })
    {
      image.stack = { { id, liquify_settings{} }, reverse };
      if (!first)
        std::ranges::reverse (image.stack);
      const auto old = frame ();
      std::ranges::reverse (image.stack);
      select (0);
      const auto prior = editor.current ();
      const auto count = editor.revisions ().size ();
      const bool rejected = !place (old, right) && editor.current () == prior
                            && editor.revisions ().size () == count;
      std::println (stderr, "retained reorder {} refused {}", first, rejected);
      check (rejected);
      const auto current = frame ();
      image.stack.insert (image.stack.begin (),
                          { { 7 }, exposure_settings{ 1 } });
      select (0);
      check (place (current, right));
      const auto fresh = editor.control (id)->params.as<liquify_settings> ();
      check (fresh.nodes.size () == 1
             && fresh.nodes[0].coordinates == control_space::original);
      check (fresh.nodes[0].point == warp_point{ .25f, .375f });
    }
  for (const auto phase : { drag_phase::cancel, drag_phase::end })
    {
      image.stack = { { flip, flip_settings{ orientation::upright } },
                      { id, liquify_settings{} } };
      select (0);
      check (tool.drag (drag_phase::begin, left, frame ()));
      image.stack.front () = reverse;
      const auto changed = cases::valid (image);
      check (editor.apply (changed) == edit_result::changed);
      panel.refresh (*editor.control (id));
      tool.drag (phase, right, frame ());
      std::println (stderr, "changed input during drag, no edit {}",
                    editor.current () == changed);
      check (editor.current () == changed);
    }
  image.stack = { { { 7 }, exposure_settings{} }, { id, liquify_settings{} } };
  select (0);
  const auto visible = frame ();
  check (tool.drag (drag_phase::begin, left, visible));
  image.stack.front ().params = exposure_settings{ 1 };
  check (editor.apply (cases::valid (image)) == edit_result::changed);
  panel.refresh (*editor.control (id));
  check (tool.drag (drag_phase::end, left, visible));
  const auto fresh = editor.control (id)->params.as<liquify_settings> ();
  check (fresh.nodes.size () == 1
         && fresh.nodes[0].point == warp_point{ .25f, .375f });
  panel.unbind ();
}
}

int
main ()
{
  cases::profile files;
  gtk_init ();
  _liquify ();
  const cases::labels photo (120, 80);
  const auto original = std::make_shared<const decoded_image> (photo.image);
  constexpr instance_id light{ 1 };
  const auto initial
      = cases::valid (photo.photo ({ { light, exposure_settings{} } }));
  edit_events events;
  edit_session editor (initial);
  edit_actions actions (editor, events);
  const auto target = editor.prepare (crop_settings{}).value ();
  const auto view = std::make_shared<render_view> (editor.id (), view_id{ 2 });
  const auto canvas = gtk::hold (image_canvas ("test", view, original));
  canvas_tool tool;
  const panel_context context{ .editor = editor,
                               .actions = actions,
                               .events = events,
                               .facts = {},
                               .original = original,
                               .take_canvas = [&] (canvas_tool t)
                                 {
                                   tool = t;
                                   return claim_canvas (canvas.get (),
                                                        std::move (t));
                                 } };
  const auto def = std::ranges::find (
      editor_panels (), std::string_view ("crop"), &panel_definition::name);
  auto panel = def->build (context, target);
  const auto widget = gtk::hold (panel.widget);
  panel.focus (true);
  const auto show = [&] (std::optional<instance_id> through = {})
    {
      const auto request = photo.request (
          *initial, { .region = {}, .grid = { .5 }, .through = through });
      return canvas_frame{
        { request->options.region, request->options.grid, { 20, 70 }, 4 },
        cases::preview_view (request, *original),
        original
      };
    };
  const auto full = show (), prefix = show (light);
  const pointer_sample left{ 22, 150 }, moved{ 62, 150 };
  check (!full.project (target) && project_control (full, context, target));
  auto empty = full;
  empty.original.reset ();
  check (!empty.project (light) && !project_control (empty, context, target));
  check (!project_control (prefix, context, target));
  check (!tool.drag (drag_phase::begin, left, prefix) && editor.untouched ());
  for (const bool cancel : { true, false })
    {
      check (tool.drag (drag_phase::begin, left, full));
      check (tool.drag (drag_phase::update, moved, full));
      check (editor.control (target)->enabled && !full.project (target));
      const auto live = project_control (full, context, target).value ();
      check (live.bounds.width == 120 && live.map.bounds.width == 60);
      // the retained frame moves with pan and zoom while the edit is newer
      auto zoomed = full;
      zoomed.map.origin = { -90, 80 };
      zoomed.map.scale = 8;
      const auto q = project_control (zoomed, context, target).value ();
      check (zoomed.map.forward (q.forward (point_in<space::input>{ 20, 30 }))
             == pixel_point{ -8, 202 });
      check (!project_control (prefix, context, target));
      check (tool.drag (cancel ? drag_phase::cancel : drag_phase::end,
                        { 102, 150 }, prefix));
      check (!editor.dragging ());
      if (cancel)
        check (editor.untouched () && editor.current () == initial);
    }
  // the last event on the truncated frame cannot change the previous update
  check (editor.revisions ().size () == 2);
  check (editor.control (target)->params.as<crop_settings> ().area (
             { 0, 0, 120, 80 })
         == pixel_rect{ 20, 0, 100, 80 });
  panel.unbind ();
}
