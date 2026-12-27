/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/tonecurve/settings.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/operations.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <stdexcept>

using namespace dt;

namespace
{
using sample = std::array<float, 4>;
using lab = std::array<double, 3>;
constexpr std::array swatches{ sample{ 50, 0, 0, .75f },
                               sample{ 37, 22, -12, .25f },
                               sample{ .5f, -4, 6, .375f },
                               sample{ 125, 150, -154, .5f },
                               sample{ 100, 0, 0, .875f } };
constexpr pixel_rect bounds{ -6, 9, int (swatches.size ()), 2 };

void
_check (const image_buffer &pixels, int i, lab value, double tolerance)
{
  for (int c = 0; c < 3; ++c)
    {
      const float got = pixels (bounds.x + i, bounds.y, c);
      if (!(std::abs (got - value[c]) < tolerance))
        throw std::runtime_error (std::format (
            "swatch {}, channel {} expected {}, got {}", i, c, value[c], got));
    }
}
}

int
main (int argc, char **argv)
{
  using ops::tone_space;
  using ops::tonecurve_settings;
  const auto target = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  auto input = image_buffer::allocate (
      bounds, { color_model::lab, channel_role::alpha }, { .5 });
  for (int y = bounds.y; y < bounds.y + bounds.height; ++y)
    for (std::size_t i = 0; i < swatches.size (); ++i)
      for (int c = 0; c < 4; ++c)
        input (bounds.x + int (i), y, c) = swatches[i][c];

  const auto run = [&] (const operation_values &values)
    {
      auto result
          = cases::apply (values, input, target, memory_budget (8 << 20));
      if (result.stats.target != target || result.pixels.bounds () != bounds
          || result.pixels.grid () != input.grid ()
          || result.pixels.format () != input.format ())
        throw std::runtime_error ("changed backend, format or grid");
      for (std::size_t i = 0; i < swatches.size (); ++i)
        if (result.pixels (bounds.x + int (i), bounds.y, 3) != swatches[i][3])
          throw std::runtime_error ("changed alpha");
      return result.pixels;
    };
  const auto &spec = operation ("tonecurve");
  const auto initial = defaults (spec.name);
  auto p = initial.as<tonecurve_settings> ();
  if (spec.order != 48 || spec.initial || spec.model != color_model::lab
      || spec.aliases || std::string_view (spec.label) != "tone curve"
      || spec.presets.size () != 10 || p.space != tone_space::rgb
      || p.preserve_colors != 3
      || p.methods[0] != interpolation::monotone_hermite
      || p.curves[0].size () != 2 || p.curves[1].size () != 3
      || p.curves[1] != p.curves[2])
    return 1;

  // CPU results from 568e41788a src/iop/tonecurve.c:384-505. the Lab
  // conversion and two truncated 16-bit lookups can move a sample by a bin
  _check (run (initial), 1, { 36.99679, 21.99866, -11.99928 }, .01);
  p.space = tone_space::independent;
  p.curves[1][1].y = .55;
  const auto adjusted = run (p);
  _check (adjusted, 0, { 50, 256 * .05, 0 }, 1. / 256);
  _check (adjusted, 1, { 36.99951, 34.10938, -12 }, .004);
  _check (adjusted, 3, { 124.9971, 150.4046, -160.2842 }, .01);

  p.unbound_ab = false;
  _check (run (p), 3, { 124.9971, 127.99609375, -128 }, .004);
  p.unbound_ab = true;

  edit image{};
  image.stack = { { instance_id{ 8 }, p } };
  if (*decode_edit (encode_edit (cases::valid (image))) != image)
    return 2;
  for (const auto &preset : spec.presets)
    {
      image.stack.front ().params = { spec.name, preset.fields };
      if (*decode_edit (encode_edit (cases::valid (image))) != image)
        return 3;
    }

  p.curves[0].back ().y = .75;
  p.space = tone_space::lab;
  const auto linked = run (p);
  _check (linked, 0, { 37.5, 0, 0 }, .002);
  _check (linked, 1, { 27.74963, 16.49978, -8.999881 }, .002);
  _check (linked, 2, { .3738403, -2.996826, 4.495239 }, .002);
  p.space = tone_space::xyz;
  _check (run (p), 1, { 27.74811, 16.71229, -9.458632 }, .01);
  p.space = tone_space::rgb;
  constexpr std::array expected{
    lab{ 27.72516, 16.55865, -9.042274 }, lab{ 27.7481, 18.15961, -9.905237 },
    lab{ 27.28541, 17.96754, -9.800476 }, lab{ 27.48337, 18.04972, -9.845299 },
    lab{ 26.34009, 17.57515, -9.586448 }, lab{ 26.8347, 17.78045, -9.698427 },
    lab{ 27.38154, 18.00743, -9.822237 }
  };
  for (int i = 0; i < 7; ++i)
    {
      p.preserve_colors = i;
      _check (run (p), 1, expected[i], .01);
    }
  p = tonecurve_settings{};
  p.space = tone_space::independent;
  p.curves[0] = { { 0, 0 }, { .25, .5 }, { 1, 1 } };
  // first interval midpoint. natural second derivatives (0,-4), or
  // Hermite slopes (2,1) and (2,4/3)
  constexpr std::array midpoint{ .265625, .28125, .25 + 1. / 48 };
  constexpr std::array lightness{ 80.55573, 70.37048, 74.07379 };
  for (int i = 0; i < 3; ++i)
    {
      p.methods[0] = interpolation (i);
      if (std::abs (spline (p.curves[0], p.methods[0], .125) - midpoint[i])
          > 1e-12)
        return 4;
      _check (run (p), 0, { lightness[i], 0, 0 }, .002);
    }
  for (auto bad : { std::vector<float>{ 0, 0 }, std::vector<float>{ 0, 0, 1 },
                    std::vector<float>{ .1f, 0, .1f, 1 },
                    std::vector<float>{ .7f, 0, .6f, 1 },
                    std::vector<float>{ 0, -.1f, 1, 1 },
                    std::vector<float>{
                        0, 0, 1, std::numeric_limits<float>::infinity () } })
    {
      auto values = initial;
      values.fields.at ("a") = std::move (bad);
      if (valid_operation (values))
        return 5;
    }
  p.curves[0] = { { 0, .00002 }, { .225, .00002 }, { .25, 1 } };
  const auto steep = run (p);
  if (!std::isfinite (steep (bounds.x + 3, bounds.y, 0)))
    return 6;

  // a common gain cannot tint a neutral, even when the fitted power is steep
  p.space = tone_space::rgb;
  p.preserve_colors = 4;
  p.curves[0] = { { .9554389, 0 }, { 1, .24359229 } };
  const auto bright = run (p);
  if (!(bright (bounds.x + 4, bounds.y, 0) > 100)
      || bright (bounds.x + 4, bounds.y, 1) != 0
      || bright (bounds.x + 4, bounds.y, 2) != 0)
    return 7;
}
