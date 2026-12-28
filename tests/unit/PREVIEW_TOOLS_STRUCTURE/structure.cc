/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/ashift/structure.h"
#include "ops/exposure/settings.h"
#include "tests/unit/OP_crop/labels.h"

using namespace dt;
using namespace dt::ops;
using cases::check;

namespace
{
constexpr pixel_rect native{ 0, 0, 355, 237 };
constexpr instance_id target{ 2 };

void
_input (bool serial)
{
  cases::labels photo (native.width, native.height);
  auto &rgb = std::get<image_buffer> (photo.image.pixels);
  for (int y = 0; y < native.height; ++y)
    for (int x = 0; x < native.width; ++x)
      for (int c = 0; c < 3; ++c)
        rgb (x, y, c) = x % 80 < 40 ? .0625f : .375f;
  const auto image
      = photo.photo ({ { { 1 }, exposure_settings{ .ev = 1 } },
                       { target, ashift_settings{ .rotation = 90 } },
                       { { 3 }, exposure_settings{ .ev = -2 } } });
  render_options options{};
  options.grid = { .5, .75, -.25 };
  options.through = target;
  options.unframed.insert (target);
  const auto request = photo.request (image, options);
  const auto reduce
      = [&] (device_chain &chain, const image_buffer &input,
             const bound_operation &op, const operation_context &context,
             const memory_budget &budget, std::stop_token stop)
    {
      check (context.instance == target && context.frame.native == native);
      check (op.settings.as<ashift_settings> ().rotation == 90);
      check (input.grid () == options.grid);
      check (input.bounds () == pixel_rect{ -1, 0, 179, 119 });
      chain.read_host (input);
      check (std::abs (input (5, 8) - .125f) < 1e-5f);
      check (std::abs (input (30, 8) - .75f) < 1e-5f);
      return typed_settings (ashift_structure (chain, input, native, false,
                                               false, false, budget, stop));
    };
  const memory_budget budget (32 << 20);
  tile_stats stats;
  {
    const auto report = analyze_tiled (request, photo.image, reduce, budget,
                                       { 44, 32, serial, &stats });
    check (stats.whole_frame == serial && (serial || stats.tiles > 1));
    const auto &lines = report.as<ashift_detection> ().lines;
    check (std::ranges::count (lines, true, &ashift_guide::selected) >= 6);
    for (int x = 40; x < native.width; x += 40)
      check (std::ranges::any_of (
          lines,
          [x] (const ashift_guide &g)
            {
              return g.selected && g.vertical (native)
                     && std::abs (g.line.x1 * native.width - x) < 3
                     && std::abs (g.line.x2 * native.width - x) < 3;
            }));
    check (budget.used () >= lines.size () * sizeof (ashift_guide)
           && budget.used () < 4096);
  }
  check (!budget.used ());
  const memory_budget small (budget.peak () - 1);
  bool refused = false;
  try
    {
      analyze_tiled (request, photo.image, reduce, small, { 44, 32, serial });
    }
  catch (const std::bad_alloc &)
    {
      refused = true;
    }
  check (refused && !small.used ());
}

void
_grid ()
{
  constexpr int w = 179, h = 119;
  constexpr sample_format format{ color_model::rgb, channel_role::alpha };
  auto bytes = std::make_shared<float[]> (4 * w * h);
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x)
      for (int c = 0; c < 3; ++c)
        bytes[(y * w + x) * 4 + c] = x % 40 < 20 ? .1f : .8f;
  const auto plain
      = image_buffer::borrow (bytes, 4 * w * h, w * 4, { 0, 0, w, h }, format);
  const auto reduced = image_buffer::borrow (
      bytes, 4 * w * h, w * 4, { -1, 0, w, h }, format, { .5, .75, -.25 });
  const memory_budget budget (4 << 20);
  device_stats stats{ backend::cpu };
  device_chain chain (stats, budget, {});
  const auto a = ashift_structure (chain, plain, plain.bounds (), false, false,
                                   false, budget);
  const auto b
      = ashift_structure (chain, reduced, native, false, false, false, budget);
  check (!a.lines.empty () && a.lines.size () == b.lines.size ());
  for (std::size_t i = 0; i < a.lines.size (); ++i)
    {
      const auto &source = a.lines[i].line, &target = b.lines[i].line;
      check (
          std::abs (target.x1 * native.width - (2 * (source.x1 * w - 1) + .75))
          < 1e-4);
      check (std::abs (target.y1 * native.height - (2 * source.y1 * h - .25))
             < 1e-4);
    }
}

void
_admission ()
{
  const auto input = image_buffer::allocate (
      native, { color_model::rgb, channel_role::alpha });
  const memory_budget budget (std::size_t (native.width) * native.height * 12);
  device_stats stats{ backend::cpu };
  device_chain chain (stats, budget, {});
  bool refused = false;
  try
    {
      ashift_structure (chain, input, native, false, false, false, budget);
    }
  catch (const std::bad_alloc &)
    {
      refused = true;
    }
  check (refused && !budget.used ());
  std::stop_source cancel;
  cancel.request_stop ();
  bool canceled = false;
  try
    {
      ashift_structure (chain, input, native, true, true, true, budget,
                        cancel.get_token ());
    }
  catch (const job_canceled &)
    {
      canceled = true;
    }
  check (canceled && !budget.used ());
}
}

int
main ()
{
  _input (false);
  _input (true);
  _grid ();
  _admission ();
}
