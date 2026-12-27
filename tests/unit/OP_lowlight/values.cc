/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/lowlight/settings.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/operations.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <stdexcept>

using namespace dt;

namespace
{
using lab = std::array<double, 3>;
using sample = std::array<float, 4>;

lab
_night_response (const sample &p, double weight, double shift)
{
  constexpr double d = 6. / 29.;
  const auto linear = [] (double t)
    { return t > d ? t * t * t : 3 * d * d * (t - 4. / 29.); };
  const auto nonlinear = [] (double t)
    { return t > d * d * d ? std::cbrt (t) : t / (3 * d * d) + 4. / 29.; };

  const double f = (p[0] + 16.) / 116.;
  const double x = linear (f + p[1] / 500.);
  const double y = linear (f);
  const double z = linear (f - p[2] / 200.);
  const double response = std::clamp (
      y * (.665 * (y + .8249 * z) / std::max (.9642 * x, .01) - .175), 0., 1.);
  const double fx = nonlinear (std::lerp (response, x, weight));
  const double fy = nonlinear (std::lerp (response, y, weight));
  const double fz
      = nonlinear (std::lerp (response * linear (1 + shift / 200), z, weight));
  return { 116 * fy - 16, 500 * (fx - fy), 200 * (fy - fz) };
}

constexpr std::array swatches{
  sample{ 50, 0, 20, .125f },     sample{ 50, 0, -20, .25f },
  sample{ 50, 40, 0, .375f },     sample{ 10, -30, -35, .5f },
  sample{ 108, -25, -50, .625f }, sample{ -5, -10, 4, .75f },
  sample{ 7.5, -10, -30, 1 },     sample{ 0, 0, 0, 0 }
};
constexpr pixel_rect bounds{ -6, 9, int (swatches.size ()), 2 };

operation_values
_preset (const char *name)
{
  const auto &spec = operation ("lowlight");
  const auto found = std::ranges::find (spec.presets, std::string_view (name),
                                        &operation_preset::label);
  if (found == spec.presets.end ())
    throw std::runtime_error ("missing lowlight preset");
  return { spec.name, found->fields };
}
}

int
main (int argc, char **argv)
{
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

  const auto check
      = [&] (const operation_values &p,
             const std::array<double, swatches.size ()> &weights, double shift)
    {
      const auto result
          = cases::apply (p, input, target, memory_budget{ 4 * 1024 * 1024 });
      const auto &output = result.pixels;
      if (result.stats.target != target || output.bounds () != bounds
          || output.format () != input.format ()
          || output.grid () != input.grid ())
        throw std::runtime_error ("unexpected backend, frame or format");
      for (std::size_t i = 0; i < swatches.size (); ++i)
        {
          const auto expected
              = _night_response (swatches[i], weights[i], shift);
          for (int y = bounds.y; y < bounds.y + bounds.height; ++y)
            {
              const int x = bounds.x + int (i);
              for (int c = 0; c < 3; ++c)
                if (!(std::abs (output (x, y, c) - expected[c]) < .007))
                  throw std::runtime_error ("incorrect XYZ response at swatch "
                                            + std::to_string (i));
              if (output (x, y, 3) != swatches[i][3])
                throw std::runtime_error ("changed alpha");
            }
        }
      return result.pixels;
    };

  const auto &spec = operation ("lowlight");
  constexpr std::array<std::string_view, 9> ordered{
    "daylight", "indoor bright", "indoor dark",       "indoor dim",
    "night",    "night street",  "night street dark", "night street lit",
    "twilight"
  };
  if (spec.order != 63 || spec.aliases || spec.model != color_model::lab
      || spec.initial
      || !std::ranges::equal (spec.presets, ordered, {},
                              &operation_preset::label))
    return 1;
  const auto default_values = defaults (spec.name);
  if (default_values != operation_values (ops::lowlight_settings{}))
    return 2;
  check (default_values, { .5, .5, .5, .5, .5, .5, .5, .5 }, 0);
  check (_preset ("daylight"), { 1, 1, 1, 1, 1, 1, 1, 1 }, 0);
  // exact Hermite midpoints at L*=50 and 10 for the published twilight knots
  check (_preset ("twilight"),
         { .245, .245, .245, .08, 1, .07, .07685546875, .07 }, 50);
  const auto uneven = _preset ("night street dark");
  const auto &knots = uneven.as<ops::lowlight_settings> ();
  if (knots.transition_x[1] != .15f || knots.blueness != 40
      || std::abs (ops::lowlight_curve (knots) (.075f)
                   - (.01 + (.15 / 8) * (.02 / .35 - .05 / .4)))
             > 1e-7)
    return 3;

  auto night = _preset ("night");
  if (night.get ("blueness") != 50)
    return 4;
  check (night, {}, 50);
  night.fields.at ("blueness") = 30.f;
  const auto full_night = check (night, {}, 30);
  if (std::abs (full_night (bounds.x, bounds.y, 0) - 46.107) > .001
      || std::abs (full_night (bounds.x + 1, bounds.y, 0) - 58.520) > .001)
    return 5;

  edit image{};
  image.stack = { { instance_id{ 8 }, uneven } };
  if (*decode_edit (encode_edit (cases::valid (image))) != image)
    return 6;

  for (auto x :
       { std::vector<float>{ 0, .3f, .3f, .5f, .8f, 1 },
         std::vector<float>{ 0, .9f, .4f, .6f, .8f, 1 },
         std::vector<float>{ .1f, .2f, .4f, .6f, .8f, 1 },
         std::vector<float>{ 0, .2f, .4f, .6f, 1 },
         std::vector<float>{ 0, .2f, .4f, .6f, .8f,
                             std::numeric_limits<float>::infinity () } })
    {
      auto malformed = uneven;
      malformed.fields.at ("transition_x") = std::move (x);
      if (valid_operation (malformed))
        return 7;
    }
  auto invalid_weight = uneven;
  invalid_weight.fields.at ("transition_y")
      = std::vector<float>{ 0, .2f, .4f, .6f, .8f, 2.01f };
  if (valid_operation (invalid_weight))
    return 8;
  for (float blue : { -1.f, 101.f, std::numeric_limits<float>::quiet_NaN () })
    {
      auto malformed = uneven;
      malformed.fields.at ("blueness") = blue;
      if (valid_operation (malformed))
        return 9;
    }
}
