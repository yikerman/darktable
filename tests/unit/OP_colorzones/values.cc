/*
    This file is part of darktable,
    Copyright (C) 2009-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/colorzones/tool.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/operations.h"

#include <format>
#include <iostream>
#include <source_location>
#include <stdexcept>

using namespace dt;
using namespace dt::ops;

namespace
{
void
_check (bool ok, std::source_location line = std::source_location::current ())
{
  if (!ok)
    throw std::runtime_error (
        std::format ("color zones assertion at {}", line.line ()));
}

void
_near (double got, double expected, double error = .002,
       std::source_location line = std::source_location::current ())
{
  if (!(std::abs (got - expected) < error))
    throw std::runtime_error (
        std::format ("line {} expected {} +/- {}, got {}", line.line (),
                     expected, error, got));
}

void
_curves ()
{
  constexpr auto periodic = curve_sampling::periodic;
  for (auto method :
       { interpolation::catmull_rom, interpolation::monotone_hermite,
         interpolation::cubic_spline })
    {
      const curve_points quarter{ { .25, .25 }, { .75, .75 } };
      // equal width, opposite secants give zero slopes and smoothstep on each
      // half
      _near (spline (quarter, method, 0, periodic), .5, 1e-12);
      _near (spline (quarter, method, 1, periodic), .5, 1e-12);
      _near (spline (quarter, method, .875, periodic), .671875, 1e-12);
      std::array<float, 17> lut;
      sample_curve (quarter, method, lut, periodic);
      _check (lut[0] == lut[16]);
      _check (lut[14] == std::round (.671875 * 65535) / 65536);
      sample_curve ({ { .7, .125 } }, method, lut, periodic);
      _check (std::ranges::all_of (lut, [] (float y) { return y == .125; }));
    }
  // common/splines.cpp:774-834 truncates the mixed endpoint -1/4 to
  // -16383 in the constant tail, while clipping the interpolated segment
  std::array<float, 17> mixed;
  sample_curve ({ { .25, .25 }, { .75, .75 } }, interpolation::catmull_rom,
                mixed, curve_sampling::bounded, 3);
  _check (mixed[0] == 49153. / 65536 && mixed[4] == 0
          && mixed[12] == 65535. / 65536 && mixed[16] == 16382. / 65536);

  // a periodic cubic has matching second derivatives even at the seam
  const curve_points asymmetric{
    { 0, .4 }, { .15, .7 }, { .375, .35 }, { .875, .5 }
  };
  const auto cubic = [&] (double x)
    { return spline (asymmetric, interpolation::cubic_spline, x, periodic); };
  constexpr double h = .00001;
  _near ((cubic (h) - 2 * cubic (2 * h) + cubic (3 * h)) / (h * h),
         (cubic (1 - h) - 2 * cubic (1 - 2 * h) + cubic (1 - 3 * h)) / (h * h),
         .05);
  colorzones_settings p;
  zone_curve tool (p, 1);
  _check (tool.insert ({ .251, .3 }) < 0);
  tool.brush ({ .25, .7 }, .25);
  _near (tool.points[0].y, .7, 1e-8);
  _near (tool.points[1].y, .5 + .2 * std::exp (-4), 1e-8);
  tool.remove (1, false);
  tool.remove (0, false);
  _check (tool.points == curve_points{ { .5, .5 } });
  const picker_values pick{ { 50, 20, .4f },
                            { 25, 10, .3f },
                            { 75, 30, .6f } };
  for (int dir : { -1, 0, 1 })
    {
      tool.create ({ pick, zone_axis::hue }, dir);
      _check (tool.points.size () == 7);
      _near (tool.points[1].x, .28);
      _near (tool.points[2].y, .5 + .1 * dir);
      _near (tool.points[3].y, .5 + .2 * dir);
      _near (tool.points[5].x, .62);
    }
}
}

int
main (int argc, char **argv)
{
  _curves ();
  const auto target = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  using pixel = std::array<float, 4>;
  constexpr std::array swatches{
    pixel{ 25, 20, 0, .25f },   pixel{ 75, 20, 0, .5f },
    pixel{ 50, 8, 0, .75f },    pixel{ 50, 40, 0, 1 },
    pixel{ 50, 0, 20, .25f },   pixel{ 50, 0, -20, .5f },
    pixel{ 50, 0, 0, .75f },    pixel{ 50, -20, 0, 1 },
    pixel{ 50, 64, 0, .5f },    pixel{ -12, 0, 0, .125f },
    pixel{ 125, 128, 0, .75f }, pixel{ 50, 10000, 0, .25f }
  };
  constexpr pixel_rect bounds{ -6, 3, int (swatches.size ()), 1 };
  auto input = image_buffer::allocate (
      bounds, { color_model::lab, channel_role::alpha }, { .5 });
  for (int i = 0; i < bounds.width; ++i)
    for (int c = 0; c < 4; ++c)
      input (bounds.x + i, bounds.y, c) = swatches[i][c];
  const auto run = [&] (const colorzones_settings &p)
    {
      auto context = cases::context_of (input);
      const auto result
          = run_operation (input, present (bind_operation (p)), context,
                           target, memory_budget (8 << 20));
      _check (result.stats.target == target
              && result.pixels.bounds () == bounds
              && result.pixels.grid () == input.grid ());
      auto actual = swatches;
      for (int i = 0; i < bounds.width; ++i)
        for (int c = 0; c < 4; ++c)
          {
            actual[i][c] = result.pixels (bounds.x + i, bounds.y, c);
            _check (std::isfinite (actual[i][c]));
            if (c == 3)
              _check (actual[i][c] == swatches[i][c]);
          }
      return actual;
    };
  const auto &spec = operation ("colorzones");
  const auto initial = defaults (spec.name);
  _check (std::string_view (spec.label) == "color zones" && !spec.aliases
          && spec.order == 60 && !spec.initial
          && spec.model == color_model::lab && spec.presets.size () == 6);
  auto p = initial.as<colorzones_settings> ();
  _check (p.channel == zone_axis::hue && p.mode == zone_mode::smooth
          && p.strength == 0 && run (p) == swatches);
  for (int i = 0; i < 3; ++i)
    _check (p.methods[i] == interpolation::catmull_rom
            && p.curves[i] == curve_points{ { .25, .5 }, { .75, .5 } });

  // 568e41788a CPU probe swL, retirement-reference/results.txt:10-12
  constexpr std::array expected{
    std::array{ 29.999, 18.148, 10.518, 52.592, 26.296, -26.296 },
    std::array{ 25.43, 25.43, 6.375, 59.467, 25.43, -25.43 },
    std::array{ 10., 10., 4., 20., 29.999, -18.148 }
  };
  p.curves.fill (curve_points{ { 0, .5 }, { 1, .5 } });
  p.curves[1] = { { 0, .25 }, { .25, .75 }, { 1, .25 } };
  for (int i = 0; i < 3; ++i)
    {
      p.channel = zone_axis (i);
      const auto result = run (p);
      std::cout << "selection " << i << " gives a* " << result[0][1] << " and "
                << result[1][1] << '\n';
      for (int j = 0; j < 6; ++j)
        _near (result[j][j < 4 ? 1 : 2], expected[i][j]);
    }
  edit image{};
  image.stack = { { instance_id{ 7 }, p } };
  for (const auto &choice : spec.presets)
    {
      image.stack.front ().params = preset (spec.name, choice);
      _check (*decode_edit (encode_edit (cases::valid (image))) == image);
      run (image.stack.front ().params.as<colorzones_settings> ());
    }

  for (auto mode : { zone_mode::smooth, zone_mode::strong })
    {
      p = colorzones_settings{ .channel = zone_axis::chroma, .mode = mode };
      p.curves[1] = { { 0, .25 }, { 1, .75 } };
      const auto selected = run (p);
      const double normalized
          = mode == zone_mode::smooth ? .5 : .5 / std::numbers::sqrt2;
      _near (selected[8][1], 64 * (.5 + normalized));
      const typed_settings mask (colorzones_view{ zone_axis::chroma });
      const auto diagnostic = run_device (
          target, memory_budget (8 << 20), {},
          [&] (device_chain &chain)
            {
              auto context = cases::context_of (input);
              std::optional<image_buffer> coverage;
              context.view = &mask;
              context.raster = &coverage;
              const auto result = apply_operation (
                  chain, input, present (bind_operation (p)), context);
              _check (result.raw ()->host == input.raw ()->host);
              return present (coverage);
            });
      _check (diagnostic.stats.target == target
              && diagnostic.pixels.format ().role == channel_role::coverage);
      _near (diagnostic.pixels (bounds.x + 8, bounds.y, 0),
             1 - 1 / std::numbers::sqrt2, .0001);
      p = colorzones_settings{ .mode = mode };
      p.curves[0] = { { .25, .75 } };
      p.curves[2] = { { .5, .75 } };
      const auto raised = run (p);
      const double weight = mode == zone_mode::smooth ? .75 : 1;
      _near (raised[8][0], 50 * std::exp2 (weight), .005);
      _near (raised[8][1], 64 * std::cos (std::numbers::pi * weight / 2),
             .007);
      _near (raised[8][2], 64 * std::sin (std::numbers::pi * weight / 2),
             .007);
      _near (raised[6][0], mode == zone_mode::smooth ? 50 : 100, .005);
      _check (raised[6][1] == 0 && raised[6][2] == 0);
      p.strength = -100;
      _check (run (p) == swatches);
      p.strength = -200;
      _near (run (p)[8][0], 50 * std::exp2 (-weight), .002);
    }
  operation_values values = p;
  values.patch ({ { "channel", 0 } });
  _check (values.as<colorzones_settings> ()
          == colorzones_settings{ .channel = zone_axis::lightness });
  for (auto bad : { std::vector<float>{}, std::vector<float>{ .5 },
                    std::vector<float>{ .3, .1, .3, .4 },
                    std::vector<float>{ 0, .3, 1, .4 },
                    std::vector<float>{ .5, 1.01 }, std::vector<float> (42) })
    {
      auto invalid = initial;
      invalid.fields.at ("lightness") = bad;
      _check (!valid_operation (invalid));
    }
}
