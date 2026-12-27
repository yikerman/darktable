/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/crop/settings.h"
#include "ops/liquify/tool.h"
#include "session/edit_action.h"
#include "tests/unit/OP_crop/labels.h"

using namespace dt;
using namespace dt::ops;
using cases::check;
namespace
{
constexpr warp_node center{ .point = { .5f, .375f },
                            .radius = .125f,
                            .strength = .125f };

void
_grid (backend device)
{
  const cases::labels photo (64, 48);
  const liquify_settings single{ { center } };
  const auto edit = photo.photo (
      { { { 1 }, single }, { { 2 }, crop_settings{ .5f, 0, 1, 1 } } });
  const auto out = photo.render (edit);
  check (out.pixels (0, 24) == cases::label (28, 24));
  check (out.pixels (8, 24) == cases::label (40, 24));
  check (out.pixels (3, 16) == cases::label (35, 16));
  tile_stats stats;
  const auto tiled = evaluate_tiled (photo.request (edit), photo.image,
                                     memory_budget (64 << 20),
                                     { 9, 7, false, &stats, device });
  check (!stats.retry_code
         && cases::same (tiled.pixels, out.pixels,
                         device == backend::cpu ? 0.f : .02f));

  const liquify_settings folded{ { center, center, center } };
  const auto op = present (bind_operation (folded));
  const auto change = op.geometry (cases::frame_of ({ 0, 0, 64, 48 }));
  // the same source point has two preimages. no inverse can recover both
  check (change.reverse ({ 32, 24 }) == change.reverse ({ 20, 24 }));
  for (const int channels : { 1, 4 })
    {
      auto input = image_buffer::allocate (
          { -7, 13, 64, 48 },
          channels == 1
              ? sample_format{ color_model::none, channel_role::coverage }
              : sample_format{ color_model::rgb, channel_role::alpha });
      constexpr std::array sample{ .75f, -.25f, 2.f, .625f };
      for (int y = 13; y < 61; ++y)
        for (int x = -7; x < 57; ++x)
          for (int c = 0; c < channels; ++c)
            input (x, y, c) = (x == 13 && y == 37) ? sample[c] : 0;
      auto context = cases::context_of (input);
      context.window = { 25, 37, 1, 1 };
      const auto needed = op.needs (context.frame, context.window);
      check (contains (needed, { 13, 37, 1, 1 }));
      const auto result = run_operation (input.crop (needed), op, context,
                                         device, memory_budget (1 << 20));
      check (!result.stats.retry_code);
      for (int c = 0; c < channels; ++c)
        check (result.pixels (25, 37, c) == sample[c]);
    }
}

void
_window ()
{
  // a tile origin moves this fractional source across a float exponent
  const pixel_rect frame{ -5, 7, 381, 24 }, tile{ 166, 7, 192, 4 };
  const liquify_settings p{
    { { .radius = { .05f, .72406715f }, .center = .099491365f, .feather = 1 } }
  };
  auto input = image_buffer::allocate (
      frame, { color_model::none, channel_role::coverage });
  for (int y = 7; y < 31; ++y)
    for (int x = -5; x < 376; ++x)
      input (x, y) = float (x & 1);
  const auto op = present (bind_operation (p));
  auto ctx = cases::context_of (input);
  const auto render = [&]
    {
      return run_operation (input.crop (op.needs (ctx.frame, ctx.window)), op,
                            ctx, backend::cpu, memory_budget (1 << 20))
          .pixels;
    };
  const auto whole = render ();
  ctx.window = tag<space::output> (tile);
  check (cases::same (whole.crop (tile), render (), 1e-6f));
}

void
_modes (backend device)
{
  const cases::labels photo (64, 48);
  const auto &input = photo.image.rgb ();
  auto plane = image_buffer::allocate (
      input.bounds (), { color_model::none, channel_role::coverage });
  for (int y = 0; y < 48; ++y)
    for (int x = 0; x < 64; ++x)
      plane (x, y) = x / 64.f;
  const auto initial
      = cases::valid (photo.photo ({ { { 1 }, liquify_settings{} } }));
  edit_events events;
  edit_session editor (initial);
  edit_actions actions (editor, events);
  for (const auto mode :
       { warp_mode::linear, warp_mode::grow, warp_mode::shrink })
    {
      auto n = center;
      n.mode = mode;
      n.strength = .0625f;
      n.center = 1.f / 3;
      n.feather = 2.f / 3;
      const liquify_settings p{ { n } };
      check (actions.send (editor.id (), replace_settings{ { 1 }, p })
             == action_result::changed);
      const auto stored = decode_edit (encode_edit (editor.current ()));
      check (stored->stack.front ().params.as<liquify_settings> () == p);
      check (actions.send (editor.id (), undo{}) == action_result::changed
             && editor.current () == initial);
      const auto change = present (bind_operation (p))
                              .geometry (cases::frame_of (input.bounds ()));
      for (double x = 21; x < 44; x += .25)
        for (double y = 14; y < 34; y += .75)
          {
            const auto back = change.forward (change.reverse ({ x, y }));
            check (std::hypot (back.x - x, back.y - y) < 1e-5);
          }
      const auto result
          = cases::apply (p, plane, device, memory_budget (1 << 20));
      check (!result.stats.retry_code);
      check (result.pixels (32, 24)
             == (mode == warp_mode::linear ? 30 : 32) / 64.f);
      // x(t)=t. the reference extrapolates from the upper sample at 41/82
      const double t = 40. / 82, weight = 1 - (1 - t) * (1 - t) * (1 + 2 * t);
      const double step = mode == warp_mode::linear ? -2
                          : mode == warp_mode::grow ? -1
                                                    : 1;
      check (std::abs (result.pixels (36, 24) * 64 - (36 + step * weight))
             < .001);
      check (result.pixels (40, 24) == 40 / 64.f);
    }
}

void
_paths ()
{
  auto a = center, b = center;
  a.point = { .25f, .25f };
  b.point = { .75f, .25f };
  b.segment = warp_segment::line;
  liquify_settings p{ { a, b } };
  const auto line = p;
  warp_drag (p, { warp_handle::radius, 0 }, { .5f, .25f });
  warp_drag (p, { warp_handle::center, 0 }, { .25f, .3125f });
  warp_drag (p, { warp_handle::feather, 0 }, { .25f, .75f });
  check (p.nodes[0].radius == warp_point{ .25f, 0 }
         && p.nodes[0].center == .25f && p.nodes[0].feather == 1);
  p = line;
  const cases::labels photo (64, 48);
  const auto render
      = [&] { return photo.render (photo.photo ({ { { 1 }, p } })).pixels; };
  const auto straight = render ();
  check (straight (32, 16) < cases::label (32, 16) - 1);
  check (straight (32, 24) == cases::label (32, 24));
  const auto hit = warp_pick (p, {}, warp_point{ .5f, .25f }, .01f);
  check (hit.handle == warp_handle::path);
  warp_click (p, hit, true);
  smooth_warps (p);
  check (p.nodes[1].segment == warp_segment::curve
         && cases::same (render (), straight, .001f));
  warp_click (p, hit, false);
  check (p.nodes.size () == 3
         && std::abs (p.nodes[1].point - warp_point{ .5f, .25f }) < 1e-6f);
  warp_drag (p, { warp_handle::knot, 1 }, { .5f, .5f });
  smooth_warps (p);
  const auto curved = render ();
  check (curved (32, 32) < cases::label (32, 32) - 1);
  check (curved (32, 16) == cases::label (32, 16));
  for (const auto joint : { warp_joint::cusp, warp_joint::smooth,
                            warp_joint::symmetrical, warp_joint::autosmooth })
    {
      warp_click (p, { warp_handle::knot, 1 }, false);
      check (p.nodes[1].joint == joint);
      const auto before = p.nodes[2].first;
      warp_drag (p, { warp_handle::second, 1 }, { .4f, .45f });
      if (joint == warp_joint::cusp)
        check (p.nodes[2].first == before);
      if (joint == warp_joint::smooth)
        check (std::abs (std::abs (p.nodes[2].first - p.nodes[1].point)
                         - std::abs (before - p.nodes[1].point))
               < 1e-6f);
      if (joint == warp_joint::symmetrical)
        check (p.nodes[2].first == warp_point{ .6f, .55f });
      smooth_warps (p);
      const auto valid = cases::valid (photo.photo ({ { { 1 }, p } }));
      check (*decode_edit (encode_edit (valid)) == *valid);
    }
  warp_delete (p, { warp_handle::knot, 1 });
  check (p.nodes.size () == 2);
  warp_delete (p, { warp_handle::path, 1 });
  check (p.nodes.empty ());
  check (!valid_operation (liquify_settings{ { b } }));
  a.radius = 0;
  check (!valid_operation (liquify_settings{ { a } }));
  check (!valid_operation (liquify_settings{ std::vector<warp_node> (101) }));
  check (valid_operation (line));
}
}
int
main (int argc, char **argv)
{
  const auto device = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  _window ();
  _grid (device);
  _modes (device);
  _paths ();
}
