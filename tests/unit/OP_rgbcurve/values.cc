/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/rgbcurve/settings.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/operations.h"

#include <cmath>
#include <format>
#include <limits>
#include <source_location>
#include <stdexcept>

using namespace dt;

namespace
{
void
_near (double got, double expected, double tolerance = 2e-5,
       std::source_location line = std::source_location::current ())
{
  if (!(std::abs (got - expected) <= tolerance))
    throw std::runtime_error (std::format ("line {}: got {}, expected {}",
                                           line.line (), got, expected));
}
}

int
main (int argc, char **argv)
{
  const auto target = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  const auto &spec = operation ("rgbcurve");
  using settings = ops::rgbcurve_settings;
  settings p;
  if (spec.order != 42 || spec.presets.size () != 10
      || defaults ("rgbcurve") != operation_values (p))
    return 1;

  constexpr std::array red{ -.1f, .0625f,  .25f, .4375f, .49999f,
                            .5f,  .50001f, .75f, 1.5f };
  constexpr pixel_rect rect{ -3, 1, int (red.size ()), 1 };
  auto in = image_buffer::allocate (
      rect, { color_model::rgb, channel_role::alpha }, { .5 });
  for (int i = 0; i < rect.width; ++i)
    {
      int x = rect.x + i;
      in (x, 1, 0) = red[i];
      in (x, 1, 1) = .125f;
      in (x, 1, 2) = .375f;
      in (x, 1, 3) = .0625f * i;
    }
  const auto render = [&] (const operation_values &values,
                           dt_colorspaces_color_profile_type_t space
                           = DT_COLORSPACE_LIN_REC709)
    {
      edit image{};
      image.stack = { { instance_id{ 4 }, values } };
      const auto restored = decode_edit (encode_edit (cases::valid (image)));
      if (*restored != image)
        throw std::runtime_error ("rgb curve round trip");
      const auto op
          = present (bind_operation (restored->stack.front ().params));
      const auto result
          = run_operation (in, op, cases::context_of (in, {}, space), target,
                           memory_budget{ 4 * 1024 * 1024 });
      if (result.stats.target != target || result.stats.retry_code
          || result.pixels.bounds () != rect
          || result.pixels.grid () != in.grid ())
        throw std::runtime_error ("unexpected device or output frame");
      for (int x = rect.x; x < rect.x + rect.width; ++x)
        _near (result.pixels (x, 1, 3), in (x, 1, 3), 0);
      return result.pixels;
    };

  // 568e41788a curve_tools.c:667 and rgbcurve.c:1728-1740,1901-1908,
  // sampled before, at and beyond the last knot
  constexpr std::array reference{
    std::array{ 0., .1440429688, .29296875, .3901367188, .4999847412,
                .4999847412, .5000017285, .9948310256, 3.225065947 },
    std::array{ 0., .1432342529, .2864532471, .3932342529, .4999847412,
                .4999847412, .5000013709, .9802550077, 3.098631859 },
    std::array{ 0., .1470031738, .2853546143, .3900146484, .4999847412,
                .4999847412, .5000016093, .9891666174, 3.175552845 }
  };
  p.mode = ops::rgbcurve_mode::independent;
  p.channels[0].points
      = { { 0, 0 }, { .125, .25 }, { .375, .3125 }, { .5, .5 } };
  for (int method = 0; method < 3; ++method)
    {
      p.channels[0].method = interpolation (method);
      const auto out = render (p);
      for (int i = 0; i < rect.width; ++i)
        {
          const int x = rect.x + i;
          _near (out (x, 1, 0), reference[method][i]);
          _near (out (x, 1, 1), .125);
          _near (out (x, 1, 2), .375);
        }
    }
  p.mode = ops::rgbcurve_mode::linked;
  p.preserve_colors = 0;
  const auto linked = render (p);
  _near (linked (rect.x, 1, 1), .25);
  _near (linked (rect.x, 1, 2), .3125);

  // an affine curve with nonzero intercept reveals the chosen norm
  p.channels[0].points = { { 0, .125 }, { 1, .625 } };
  constexpr double r = .25, g = .125, b = .375;
  constexpr double sum = r + g + b, squares = r * r + g * g + b * b;
  const std::array norms{ .22248179 * r + .71691275 * g + .06060546 * b,
                          b,
                          sum / 3,
                          sum,
                          std::sqrt (squares),
                          (r * r * r + g * g * g + b * b * b) / squares };
  const auto check = [&] (const image_buffer &out, double norm)
    {
      for (int c = 0; c < 3; ++c)
        _near (out (-1, 1, c), in (-1, 1, c) * (.5 + .125 / norm), 5e-5);
    };
  for (int i = 1; i <= 6; ++i)
    {
      p.preserve_colors = i;
      check (render (p), norms[i - 1]);
    }
  p.preserve_colors = 1;
  check (render (p, DT_COLORSPACE_LIN_REC2020),
         .27904056 * r + .67534734 * g + .0456121 * b);
  check (render (p, DT_COLORSPACE_PROPHOTO_RGB),
         .28805332 * r + .7118736 * g + .00007308 * b);
  p.compensate (true);
  _near (p.channels[0].points.front ().y, .42);
  check (render (p), norms[0]);
  p.compensate (false);
  _near (p.channels[0].points.front ().y, .125);
  p.set_mode (ops::rgbcurve_mode::independent);
  if (p.channels[1] != p.channels[0] || p.channels[2] != p.channels[0])
    return 2;
  p.channels[1].points[0].y = .3;
  p.set_mode (ops::rgbcurve_mode::linked);
  p.set_mode (ops::rgbcurve_mode::independent);
  _near (p.channels[1].points[0].y, .3);

  for (const auto &preset : spec.presets)
    {
      const operation_values values (spec.name, preset.fields);
      const auto saved = values.as<settings> ();
      if (!saved.compensate_middle_grey
          || saved.mode != ops::rgbcurve_mode::linked
          || saved.preserve_colors != 1)
        return 3;
      const auto out = render (values);
      for (int x = rect.x; x < rect.x + rect.width; ++x)
        for (int c = 0; c < 3; ++c)
          if (!std::isfinite (out (x, 1, c)))
            return 4;
    }

  const auto chart
      = ops::chart_rgbcurve (std::array{ 0.f, 0.f, .25f, .5f, 1.f, 1.f });
  for (int i = 0; i < rect.width; ++i)
    for (int c = 1; c < 3; ++c)
      in (rect.x + i, 1, c) = red[i];
  const auto mapped = render (chart);
  for (int i = 0; i < rect.width; ++i)
    {
      const double v = red[i];
      const double expected = v <= 0 || v >= 1 ? v
                              : v <= .25       ? 2 * v
                                               : (1 + 2 * v) / 3;
      for (int c = 0; c < 3; ++c)
        _near (mapped (rect.x + i, 1, c), expected);
    }
  // the highlight power exceeds the float range for scene light allowed by
  // the decoder. each output lane must still be a finite sample
  settings steep;
  steep.channels[0].points = { { .70630753f, 0 }, { 1, 1 } };
  for (int c = 0; c < 3; ++c)
    in (rect.x, 1, c) = 1e9f;
  for (int norm : { 0, 1 })
    {
      steep.preserve_colors = norm;
      const auto out = render (steep);
      for (int c = 0; c < 3; ++c)
        if (!(out (rect.x, 1, c) > 1e30f
              && std::isfinite (out (rect.x, 1, c))))
          return 8;
    }
  steep.mode = ops::rgbcurve_mode::independent;
  steep.channels[0].points = { { 0, .00002 }, { .225, .00002 }, { .25, 1 } };
  const auto clipped = render (steep);
  if (!(clipped (rect.x, 1, 0) > 1e30f
        && std::isfinite (clipped (rect.x, 1, 0))))
    return 9;
  for (double increment : { -.05, 0., .05 })
    {
      const auto picked = ops::picked_curve (.1, .35, .85, increment);
      if (picked.points.size () != 6 || !valid_curve (picked.points))
        return 5;
      _near (picked.points[2].x, .35 - increment);
      _near (picked.points[3].y, .475 + increment);
    }
  if (!valid_curve (ops::picked_curve (.2, .2, .2, 0).points))
    return 6;
  for (auto knots : { std::vector<float>{}, std::vector<float>{ 0, 0, 1 },
                      std::vector<float>{ 0, 0, .5, .75, .5, 1 },
                      std::vector<float>{ -.1f, 0, 1, 1 },
                      std::vector<float>{
                          0, 0, 1, std::numeric_limits<float>::infinity () },
                      std::vector<float> (42) })
    {
      auto invalid = defaults ("rgbcurve");
      invalid.fields.at ("blue") = std::move (knots);
      if (valid_operation (invalid))
        return 7;
    }
}
