/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/diffuse/settings.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/operations.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <source_location>
#include <stdexcept>

using namespace dt;
using ops::diffuse_settings;

static void
_expect (double actual, double expected, double tolerance,
         std::source_location caller = std::source_location::current ())
{
  if (!(std::abs (actual - expected) <= tolerance))
    throw std::runtime_error (std::format ("line {}: got {}, expected {}",
                                           caller.line (), actual, expected));
}

static double
_laplacian (auto pixels, auto guide, double direction)
{
  const double a = pixels (-1, -1) + pixels (1, 1);
  const double b = pixels (1, -1) + pixels (-1, 1);
  const double h = pixels (-1, 0) + pixels (1, 0) - 2 * pixels (0, 0);
  const double v = pixels (0, -1) + pixels (0, 1) - 2 * pixels (0, 0);
  if (direction == 0)
    return (a + b) / 4 + (h + v) / 2 - pixels (0, 0);

  // rotate diag(attenuation, 1) onto the selected direction
  const double gx = (guide (1, 0) - guide (-1, 0)) / 2;
  const double gy = (guide (0, 1) - guide (0, -1)) / 2;
  const double length = std::hypot (gx, gy);
  if (length == 0)
    return h + v;
  const double u = (direction > 0 ? gx : gy) / length;
  const double w = (direction > 0 ? gy : -gx) / length;
  const double attenuation = std::exp (-length * direction * direction);
  return (1 + (attenuation - 1) * u * u) * h
         + (1 + (attenuation - 1) * w * w) * v
         + (attenuation - 1) * u * w * (a - b) / 2;
}

static void
_single_band (const image_buffer &input, backend device,
              const memory_budget &budget)
{
  const auto bounds = input.bounds ();
  const double sigma = 1.0553651328015339;
  // the sampling grid is .5, so the first band's physical radius is 2 sigma
  const double weight = std::exp (-4 * sigma * sigma);
  constexpr std::array speeds{ &diffuse_settings::first,
                               &diffuse_settings::second,
                               &diffuse_settings::third,
                               &diffuse_settings::fourth };
  constexpr std::array directions{ &diffuse_settings::anisotropy_first,
                                   &diffuse_settings::anisotropy_second,
                                   &diffuse_settings::anisotropy_third,
                                   &diffuse_settings::anisotropy_fourth };
  constexpr int taps[]{ 1, 4, 6, 4, 1 };
  for (const double direction : { 0., -2., 2. })
    for (std::size_t order = 0; order < speeds.size (); ++order)
      {
        diffuse_settings p{ .radius = 1,
                            .sharpness = .25f,
                            .regularization = 1,
                            .variance_threshold = -1 };
        p.*speeds[order] = direction < 0 ? -.5f : .5f;
        p.*directions[order] = direction;
        const auto result = cases::apply (p, input, device, budget);
        if (result.stats.target != device || result.stats.submitted != 2
            || result.pixels.bounds () != bounds
            || result.pixels.grid () != input.grid ())
          throw std::runtime_error ("unexpected one-band execution");
        for (int y = bounds.y; y < bounds.y + bounds.height; ++y)
          for (int x = bounds.x; x < bounds.x + bounds.width; ++x)
            {
              for (int c = 0; c < 3; ++c)
                {
                  const auto sample = [&] (int a, int b)
                    {
                      return double (
                          input (std::clamp (x + a, bounds.x,
                                             bounds.x + bounds.width - 1),
                                 std::clamp (y + b, bounds.y,
                                             bounds.y + bounds.height - 1),
                                 c));
                    };
                  const auto low = [&] (int a, int b)
                    {
                      a = std::clamp (x + a, bounds.x,
                                      bounds.x + bounds.width - 1)
                          - x;
                      b = std::clamp (y + b, bounds.y,
                                      bounds.y + bounds.height - 1)
                          - y;
                      double sum = 0;
                      for (int j = -2; j <= 2; ++j)
                        for (int i = -2; i <= 2; ++i)
                          sum += taps[i + 2] * taps[j + 2]
                                 * sample (a + i, b + j);
                      return sum / 256;
                    };
                  const auto high = [&] (int a, int b)
                    { return sample (a, b) - low (a, b); };
                  double energy = 0;
                  for (int j = -1; j <= 1; ++j)
                    for (int i = -1; i <= 1; ++i)
                      energy += std::pow (high (i, j), 2);
                  const double derivatives[]{
                    _laplacian (low, low, direction),
                    _laplacian (low, high, direction),
                    _laplacian (high, low, direction),
                    _laplacian (high, high, direction)
                  };
                  const double update
                      = derivatives[order] * (p.*speeds[order]) * weight / 4;
                  const double expected
                      = sample (0, 0) + weight * high (0, 0) / 4
                        + update / (.1 + sigma * sigma * energy);
                  _expect (result.pixels (x, y, c), std::max (0., expected),
                           .000004);
                }
              _expect (result.pixels (x, y, 3), input (x, y, 3), 0);
            }
      }
}

int
main (int argc, char **argv)
{
  const auto device = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  const memory_budget budget (32 * 1024 * 1024);
  const sample_format rgba{ color_model::rgb, channel_role::alpha };
  constexpr pixel_rect bounds{ -7, 5, 29, 27 };
  auto input = image_buffer::allocate (bounds, rgba, { .5 });
  for (bool impulse : { true, false })
    {
      for (int y = bounds.y; y < bounds.y + bounds.height; ++y)
        for (int x = bounds.x; x < bounds.x + bounds.width; ++x)
          {
            const float light = impulse ? (x == 5 && y == 18 ? 3.5f : .04f)
                                        : (2 * x > y - 5 ? .9f : .15f);
            input (x, y, 0) = light;
            input (x, y, 1) = light * .7f;
            input (x, y, 2) = light * .35f;
            input (x, y, 3) = .5f + .015625f * x;
          }
      _single_band (input, device, budget);
    }

  constexpr pixel_rect frame{ -13, 9, 93, 101 };
  auto highlights = image_buffer::allocate (frame, rgba, { .5 });
  for (int y = frame.y; y < frame.y + frame.height; ++y)
    for (int x = frame.x; x < frame.x + frame.width; ++x)
      {
        highlights (x, y, 0)
            = x > 24 && x < 37 && y > 53 && y < 77 ? 3.2f : .25f;
        highlights (x, y, 1) = .25f;
        highlights (x, y, 2) = .125f;
        highlights (x, y, 3) = .5f;
      }
  const diffuse_settings masked{
    .iterations = 3, .radius = 2, .first = .1f, .third = .1f, .threshold = 3
  };
  constexpr pixel_rect window{ 27, 51, 14, 23 };
  const auto needed = cases::needs (masked, frame, window, .5);
  if (needed != pixel_rect{ 0, 24, 68, 77 })
    return 1;
  const auto full = cases::apply (masked, highlights, device, budget);
  const auto tile
      = cases::apply (masked, highlights.crop (needed), device, budget, frame);
  if (full.stats.target != device || tile.stats.target != device
      || full.stats.submitted != 13 || tile.stats.submitted != 13
      || std::abs (full.pixels (31, 64, 0) - 3.2f) < .01f)
    return 2;
  for (int y = window.y; y < window.y + window.height; ++y)
    for (int x = window.x; x < window.x + window.width; ++x)
      for (int c = 0; c < 4; ++c)
        _expect (full.pixels (x, y, c), tile.pixels (x, y, c), .000004);
  _expect (full.pixels (0, 9, 0), .25, .000001);

  const auto &spec = operation ("diffuse");
  if (spec.presets.size () != 21
      || valid_operation (diffuse_settings{ .iterations = 501 })
      || valid_operation (diffuse_settings{ .radius_center = 1025 })
      || valid_operation (diffuse_settings{ .radius = 2049 }))
    return 3;
  for (const auto &entry : spec.presets)
    {
      edit image{};
      image.stack = { { instance_id{ 1 }, preset (spec.name, entry) } };
      if (*decode_edit (encode_edit (cases::valid (image))) != image)
        return 4;
    }
}
