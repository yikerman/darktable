/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/toneequal/process.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/operations.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <numeric>
#include <source_location>
#include <stdexcept>

using namespace dt;
using namespace dt::ops;

namespace
{
void
_check (bool ok, std::source_location loc = std::source_location::current ())
{
  if (!ok)
    throw std::runtime_error (
        std::format ("tone equalizer check at line {}", loc.line ()));
}

void
_roundtrip (operation_values p)
{
  edit image{};
  image.stack = { { instance_id{ 1 }, p } };
  _check (*decode_edit (encode_edit (cases::valid (image))) == image);
}

void
_settings ()
{
  const auto &spec = operation ("toneequal");
  _check (spec.presets.size () == 13 && spec.fields.size () == 18
          && spec.order == 24);
  const auto defaults = dt::defaults ("toneequal").as<toneequal_settings> ();
  _check (defaults.details == toneequal_filter::eigf
          && defaults.method == toneequal_method::euclidean
          && defaults.iterations == 1);
  for (const auto &preset : spec.presets)
    {
      const operation_values v (spec.name, preset.fields);
      _roundtrip (v);
      const auto p = v.as<toneequal_settings> ();
      if (std::string_view (preset.label) == "simple tone curve")
        _check (p.details == toneequal_filter::none && p.blending == .01f
                && p.exposure_boost == -.5f);
      if (std::string_view (preset.label) == "relight: fill-in")
        _check (p.bands[4] == 1.33f && p.bands[0] == 0 && p.bands[8] == 0);
    }
  for (const auto &[key, bad] : operation_fields{ { "iterations", 21 },
                                                  { "noise", -2.1f },
                                                  { "smoothing", 1.68f },
                                                  { "details", 5 },
                                                  { "method", 7 },
                                                  { "feathering", 0.f },
                                                  { "blending", 0.f } })
    {
      operation_values values = defaults;
      values.fields.at (key) = bad;
      _check (!valid_operation (values));
    }
  const toneequal_reading flat{ .low = -4, .high = -4 };
  _check (toneequal_auto (defaults, flat, true) == defaults);
  _check (
      toneequal_auto (defaults, { .low = -6, .high = 0 }, false).exposure_boost
      == -1);
  _check (toneequal_auto (defaults, { .low = -7, .high = -1 }, true)
          == defaults);
  for (float smoothing : { -2.33f, 0.f, 1.67f })
    {
      toneequal_settings p{ .bands = { -2, 1, 0, .5f, -1, 2, 1, -2, .25f },
                            .smoothing = smoothing };
      const toneequal_curve curve (p);
      // every least squares residual is orthogonal to each basis function
      for (int i = 0; i < 8; ++i)
        {
          double dot = 0;
          for (int j = 0; j < 9; ++j)
            {
              const double t = (j - i * 8. / 7)
                               / std::pow (std::sqrt (2.), 1. + smoothing);
              dot += (curve (j - 8) - std::exp2 (double (p.bands[j])))
                     * std::exp (-.5 * t * t);
            }
          _check (std::abs (dot) < 1e-8);
        }
    }
}

constexpr pixel_rect frame{ -3, 2, 8, 4 };
constexpr sample_format rgba{ color_model::rgb, channel_role::alpha };

// sum the unit-sigma impulse k (1 + alpha i) exp(-alpha i) beyond
// the edge, with constant continuation (gaussian.c:40-61)
double
_tail (int distance = 1)
{
  constexpr double alpha = 1.695;
  const double e = std::exp (-alpha);
  const double k = (1 - e) * (1 - e) / (1 + 2 * alpha * e - e * e);
  return k * std::exp (-alpha * distance) / (1 - e)
         * (1 + alpha * (distance + e / (1 - e)));
}

double
_fit (double x, double mean, double variance, double feathering)
{
  const double norm = std::max (x * mean, 1e-6);
  return x + (mean - x) / (1 + feathering * variance / norm);
}

image_buffer
_guide (backend target, const image_buffer &input, const toneequal_settings &p)
{
  const auto r = run_device (
      target, memory_budget (SIZE_MAX), {},
      [&] (device_chain &chain)
        {
          return toneequal_guide (chain, input, p, cases::context_of (input));
        });
  _check (r.stats.target == target && r.pixels.grid () == input.grid ());
  return r.pixels;
}

void
_shadow_edge (backend target)
{
  const double w = _tail ();
  toneequal_settings p{ .method = toneequal_method::value,
                        .iterations = 11,
                        .feathering = .5f,
                        .contrast_boost = 12 };
  p.bands[1] = 2;
  for (float highlight : { 2.f, 1e9f })
    {
      auto input = image_buffer::allocate ({ 0, 0, 2, 1 }, rgba);
      for (int x : { 0, 1 })
        {
          input (x, 0, 0) = x ? highlight : .03125f;
          input (x, 0, 1) = -.25f;
          input (x, 0, 2) = 0;
          input (x, 0, 3) = .75f;
        }
      double lo = 0x1p-16, hi = (highlight - .0625) * 4096 + .0625;
      for (int i = 0; i < p.iterations; ++i)
        {
          const double variance = w * (1 - w) * (hi - lo) * (hi - lo);
          const auto smooth = [&] (double x, double other)
            {
              return _fit (x, std::lerp (x, other, w), variance, p.feathering);
            };
          const double next = smooth (lo, hi);
          hi = smooth (hi, lo);
          lo = next;
        }
      const auto guide = _guide (target, input, p);
      _check (std::abs (guide (0, 0, 0) / lo - 1) < 1e-5);
      _check (std::abs (guide (1, 0, 0) / hi - 1) < 1e-5);
      const auto result
          = cases::apply (p, input, target, memory_budget (SIZE_MAX));
      const double gain = toneequal_curve (p) (std::log2 (lo));
      _check (result.stats.target == target);
      _check (std::abs (result.pixels (0, 0, 1) + .25 * gain) < 1e-5);
    }
}

void
_skipped_shadow (backend target)
{
  // the model samples only the first and fifth columns. even a tiny
  // difference between them changes the fit at the unsampled shadow
  const toneequal_settings p{ .method = toneequal_method::value,
                              .blending = 100,
                              .feathering = 10000 };
  const double w = _tail ();
  for (float right : { .13f, .13013f, .13026f, .13039f })
    {
      auto input = image_buffer::allocate (frame, rgba);
      constexpr float left = .13f;
      for (int y = 2; y < 6; ++y)
        for (int x = -3; x < 5; ++x)
          {
            input (x, y, 0) = x == -2 ? 0 : x < 1 ? left : right;
            input (x, y, 1) = input (x, y, 2) = 0;
            input (x, y, 3) = 1;
          }
      const double step = right - left;
      const double mean = left + (.25 + .5 * w) * step;
      const double variance = w * (1 - w) * step * step;
      const double expected = _fit (0x1p-16, mean, variance, p.feathering);
      const auto guide = _guide (target, input, p);
      _check (std::abs (guide (-2, 2, 0) - expected) < 1e-6);
    }
}

void
_filters (backend target)
{
  auto input = image_buffer::allocate (frame, rgba, { .5 });
  for (int y = 2; y < 6; ++y)
    for (int x = -3; x < 5; ++x)
      {
        input (x, y, 0) = x < 1 ? .03125f : .875f;
        input (x, y, 1) = 0;
        input (x, y, 2) = -.015625f;
        input (x, y, 3) = .75f;
      }
  const auto context = cases::context_of (input);
  const auto guide = [&] (const toneequal_settings &p)
    { return _guide (target, input, p); };
  for (int m = 0; m < 5; ++m)
    for (float step : { 0.f, .65f })
      {
        toneequal_settings p{ .method = toneequal_method::value,
                              .details = toneequal_filter (m),
                              .iterations = 2,
                              .quantization = step };
        _roundtrip (p);
        const auto a = guide (p);
        p.bands[2] = 1.5f;
        const auto b = guide (p);
        for (int x = -3; x < 5; ++x)
          _check (a (x, 2, 0) == b (x, 2, 0));
        const auto run = run_device (
            target, memory_budget (SIZE_MAX), {}, [&] (device_chain &chain)
              { return toneequal_apply (chain, input, a, p, context); });
        const auto full
            = cases::apply (p, input, target, memory_budget (SIZE_MAX));
        _check (run.stats.submitted == 1 && run.stats.target == target
                && full.stats.target == target);
        for (int x = -3; x < 5; ++x)
          {
            const auto &out = full.pixels;
            _check (run.pixels (x, 2, 0) == out (x, 2, 0)
                    && out (x, 2, 3) == .75f && out (x, 2, 2) < 0);
            const float gain = out (x, 2, 0) / input (x, 2, 0);
            _check (gain >= .25f && gain <= 4.f
                    && std::abs (out (x, 2, 2) / input (x, 2, 2) - gain)
                           < 1e-6f);
          }
        if (m == 0)
          _check (a (-3, 2, 0) == .03125f && a (4, 2, 0) == .875f);
        else if (m == 1 || m == 3)
          {
            p.details = toneequal_filter (m + 1);
            const auto linear = guide (p);
            p.iterations = 1;
            const auto first = guide (p);
            for (int x = -3; x < 5; ++x)
              {
                const auto base = m == 1 ? input (x, 2, 0) : first (x, 2, 0);
                _check (std::abs (std::sqrt (base * linear (x, 2, 0))
                                  - a (x, 2, 0))
                        < 2e-5f);
              }
          }
      }
  toneequal_settings p{ .method = toneequal_method::value,
                        .details = toneequal_filter::guided };
  const auto smooth = guide (p);
  // the 2 by 1 reduced grid gives the same pair to both radius-one boxes
  constexpr double avg = (.03125 + .875) / 2,
                   variance = (.875 - avg) * (.875 - avg);
  _check (std::abs (smooth (-3, 2, 0)
                    - (avg + (.03125 - avg) * variance / (variance + 1)))
          < 1e-6);
  const auto eigf = guide ({ .method = toneequal_method::value });
  for (int x = -3; x <= 0; ++x)
    {
      const double w = _tail (1 - x);
      constexpr double step = .875 - .03125;
      const double fit
          = _fit (.03125, .03125 + w * step, w * (1 - w) * step * step, 1);
      _check (std::abs (eigf (x, 2, 0) - fit) < 1e-6);
    }
  auto bright = image_buffer::allocate ({ 0, 0, 20, 20 }, rgba);
  for (int y = 0; y < 20; ++y)
    for (int x = 0; x < 20; ++x)
      for (int c = 0; c < 4; ++c)
        bright (x, y, c) = 1;
  const toneequal_settings clipped{ .method = toneequal_method::value,
                                    .details = toneequal_filter::guided,
                                    .iterations = 2,
                                    .quantization = 1,
                                    .exposure_boost = 16 };
  const auto flat
      = run_device (target, memory_budget (SIZE_MAX), {},
                    [&] (device_chain &chain)
                      {
                        return toneequal_guide (chain, bright, clipped,
                                                cases::context_of (bright));
                      });
  _check (flat.stats.target == target
          && std::abs (flat.pixels (8, 8, 0) / 65536 - 1) < 1e-5f);
  p.details = toneequal_filter::none;
  auto result = run_device (
      target, memory_budget (SIZE_MAX), {},
      [&] (device_chain &chain)
        {
          auto mask = toneequal_guide (chain, input, p, context);
          const auto r = toneequal_histogram (chain, mask);
          _check (std::accumulate (r.histogram.begin (), r.histogram.end (), 0)
                      == 32
                  && std::abs (r.low + 5) < .03f
                  && std::abs (r.high + .2f) < .03f);
          _check (std::abs (toneequal_spot (chain, mask, -3, 2) + 5) < 1e-5f);
          auto view = context;
          const typed_settings show (toneequal_view{ true });
          view.view = &show;
          return toneequal_apply (chain, input, mask, p, view);
        });
  _check (result.stats.target == target && result.pixels (-3, 2, 3) == .75f);
  for (int c = 0; c < 3; ++c)
    _check (std::abs (result.pixels (-3, 2, c) - std::sqrt (7. / 255)) < 1e-6);
  // samples of a curve already in the span of the basis fit exactly
  const auto gain = [] (double ev)
    {
      double sum = 0;
      for (int j = 0; j < 8; ++j)
        {
          const double offset = ev + 8 - 8. * j / 7;
          sum += (.25 + j / 10.) * std::exp (-offset * offset / 4);
        }
      return sum;
    };
  for (int j = 0; j < 9; ++j)
    p.bands[j] = std::log2 (gain (j - 8));
  const auto fitted
      = cases::apply (p, input, target, memory_budget (SIZE_MAX));
  for (int x : { -3, 4 })
    {
      const double level = input (x, 2, 0);
      _check (
          std::abs (fitted.pixels (x, 2, 0) / level - gain (std::log2 (level)))
          < 3e-6);
    }
  const pixel_rect part{ 0, 3, 1, 1 };
  _check (cases::needs (p, frame, part) == part
          && cases::needs (toneequal_settings{}, frame, part) == frame);
  try
    {
      cases::apply (toneequal_settings{}, input.crop (part), target,
                    memory_budget (SIZE_MAX), frame);
      _check (false);
    }
  catch (const std::invalid_argument &)
    {
    }
}

void
_estimators (backend target)
{
  auto image = image_buffer::allocate ({ 3, -2, 1, 1 }, rgba);
  image (3, -2, 0) = -.25f;
  image (3, -2, 1) = .5f;
  image (3, -2, 2) = 1;
  image (3, -2, 3) = .25f;
  const auto context = cases::context_of (image);
  const std::array values{ 1.25 / 3, .375, 1., 1.75, std::sqrt (21.) / 4,
                           73. / 84, .5 };
  for (int i = 0; i < 7; ++i)
    {
      toneequal_settings p{ .method = toneequal_method (i),
                            .details = toneequal_filter::none,
                            .exposure_boost = -1,
                            .contrast_boost = 2 };
      const auto result = run_device (
          target, memory_budget (SIZE_MAX), {}, [&] (device_chain &chain)
            { return toneequal_guide (chain, image, p, context); });
      _check (result.stats.target == target
              && std::abs (result.pixels (3, -2, 0) - values[i] * .5) < 2e-6);
      _roundtrip (p);
    }
}
}

int
main (int argc, char **argv)
{
  const auto target = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  _settings ();
  _estimators (target);
  _filters (target);
  _shadow_edge (target);
  _skipped_shadow (target);
}
