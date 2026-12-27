/*
    This file is part of darktable,
    Copyright (C) 2010-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/atrous/settings.h"
#include "ir/operation_definition.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace dt::ops
{
namespace
{
using s = atrous_settings;
constexpr std::array curves{ &s::luma, &s::chroma, &s::edges, &s::luma_noise,
                             &s::chroma_noise };

bool
_increasing (const atrous_curve::knots &x)
{
  return std::ranges::adjacent_find (x, std::greater_equal{}) == x.end ();
}

bool
_valid (const s &p)
{
  for (const auto member : curves)
    {
      const auto &[x, y] = p.*member;
      if (x.front () != 0 || x.back () != 1 || !_increasing (x)
          || !std::ranges::all_of (y,
                                   [] (float v) { return v >= 0 && v <= 1; }))
        return false;
    }
  return true;
}

input_area
_needs (const s &, const operation_frame &frame, output_area window)
{
  const auto n = atrous_scales (frame).size ();
  return around (window, 2 * ((1 << n) - 1), frame);
}

operation_memory
_memory (const s &, const operation_frame &frame)
{
  const auto n = atrous_scales (frame).size ();
  // each step reads and replaces a coarse layer and a running sum
  const auto extra = n == 0 ? 0 : n == 1 ? 1 : 3;
  return { .managed_bytes_per_pixel = extra * 4 * sizeof (float) };
}

std::vector<field<s>>
_fields ()
{
  std::vector<field<s>> result;
  const auto add = [&] (atrous_curve s::*member, const char *x, const char *y,
                        const char *label)
    {
      result.push_back ({ .key = x,
                          .value = [member] (auto &p) -> auto &
                            { return (p.*member).x; },
                          .label = label,
                          .hidden = true });
      result.push_back ({ .key = y,
                          .value = [member] (auto &p) -> auto &
                            { return (p.*member).y; },
                          .label = label,
                          .hidden = true });
    };
  add (&s::luma, "luma_x", "luma_y", N_ ("luma"));
  add (&s::chroma, "chroma_x", "chroma_y", N_ ("chroma"));
  add (&s::edges, "edges_x", "edges_y", N_ ("edges"));
  add (&s::luma_noise, "luma_noise_x", "luma_noise_y", N_ ("luma threshold"));
  add (&s::chroma_noise, "chroma_noise_x", "chroma_noise_y",
       N_ ("chroma threshold"));
  result.push_back ({ .key = "mix",
                      .value = &s::mix,
                      .label = N_ ("mix"),
                      .min = -2,
                      .max = 2,
                      .tooltip = N_ ("make effect stronger or weaker") });
  return result;
}

s
_deblur (int widths, int strength)
{
  s p;
  for (std::size_t k = 0; k < p.luma.x.size (); ++k)
    {
      float sum = 0, sigma = .3f;
      for (int i = 0; i < widths; ++i, sigma *= 2)
        {
          const float d = (1 - p.luma.x[k]) / sigma;
          sum += std::exp (-d * d)
                 / (2 * sigma * std::sqrt (std::numbers::pi_v<float>));
        }
      p.luma.y[k] = p.edges.y[k] = .5f + sum / (40 - 8 * strength);
      p.luma_noise.y[k] = p.chroma_noise.y[k]
          = sum / (strength == 2 ? 192 : 128);
    }
  return p;
}

std::vector<operation_definition<s>::preset>
_presets ()
{
  s coarse, sharpen, denoise, chroma, bloom, clarity;
  coarse.luma.y = { .75f, .65f, .55f, .5f, .5f, .5f };
  coarse.chroma.y.front () = .55f;
  coarse.edges.y = { .2f, .27f, .34f, .41f, .48f, .5f };
  bloom.luma.y = { .5f, .37f, .44f, .5f, .5f, .5f };
  bloom.edges.y.fill (0);
  clarity.luma.y.fill (.6f);
  clarity.chroma.y.fill (.55f);
  clarity.edges.y.fill (0);
  chroma.edges.y.fill (0);
  chroma.chroma_noise.y = { 0, 0, 0, 0, .1f, .2f };
  for (std::size_t k = 0; k < sharpen.luma.y.size (); ++k)
    {
      sharpen.luma.y[k] += .25f * k / 6;
      denoise.luma_noise.y[k] = .2f * k / 6;
      denoise.chroma_noise.y[k] = .3f * k / 6;
    }
  auto both = denoise;
  both.luma = sharpen.luma;
  return { { N_ ("coarse"), coarse },
           { N_ ("denoise & sharpen"), both },
           { N_ ("sharpen"), sharpen },
           { N_ ("denoise chroma"), chroma },
           { N_ ("denoise"), denoise },
           { N_ ("bloom"), bloom },
           { N_ ("clarity"), clarity },
           { N_ ("deblur | large blur | strength 3"), _deblur (3, 3) },
           { N_ ("deblur | medium blur | strength 3"), _deblur (2, 3) },
           { N_ ("deblur | fine blur | strength 3"), _deblur (1, 3) },
           { N_ ("deblur | large blur | strength 2"), _deblur (3, 2) },
           { N_ ("deblur | medium blur | strength 2"), _deblur (2, 2) },
           { N_ ("deblur | fine blur | strength 2"), _deblur (1, 2) },
           { N_ ("deblur | large blur | strength 1"), _deblur (3, 1) },
           { N_ ("deblur | medium blur | strength 1"), _deblur (2, 1) },
           { N_ ("deblur | fine blur | strength 1"), _deblur (1, 1) } };
}
}

float
atrous_curve::operator() (float position) const
{
  // extrapolating the mix may cross knots. the reference then has no spline
  if (!_increasing (x))
    return 0;
  const auto slope = [&] (int k)
    {
      const auto a = std::max (k - 1, 0),
                 b = std::min (k + 1, int (x.size ()) - 1);
      return (y[b] - double (y[a])) / (x[b] - double (x[a]));
    };
  const int i = std::clamp (
      int (std::ranges::upper_bound (x, position) - x.begin ()) - 1, 0,
      int (x.size ()) - 2);
  const double h = double (x[i + 1]) - x[i];
  const double t = (position - double (x[i])) / h, u = 1 - t;
  const double value
      = u * u * ((1 + 2 * t) * y[i] + t * h * slope (i))
        + t * t * ((1 + 2 * u) * y[i + 1] - u * h * slope (i + 1));
  return float (std::clamp (value, 0., 1.));
}

atrous_curve
atrous_curve::brushed (float position, float level, float radius) const
{
  auto result = *this;
  for (std::size_t k = 0; k < x.size (); ++k)
    {
      const float d = (x[k] - position) / radius;
      result.y[k]
          = std::clamp (std::lerp (y[k], level, std::exp (-d * d)), 0.f, 1.f);
    }
  return result;
}

atrous_settings
atrous_settings::mixed () const
{
  atrous_settings result;
  const auto blend = [this] (float initial, float value)
    { return std::clamp (std::lerp (initial, value, mix), 0.f, 1.f); };
  for (auto member : curves)
    {
      auto &[x, y] = result.*member;
      const auto &source = this->*member;
      for (std::size_t k = 0; k < x.size (); ++k)
        {
          x[k] = blend (x[k], source.x[k]);
          y[k] = blend (y[k], source.y[k]);
        }
    }
  return result;
}

std::vector<float>
atrous_scales (const operation_frame &frame)
{
  const auto &r = frame.bounds;
  const double support
      = std::min (513., std::max (r.width, r.height) / 5. / frame.scale);
  std::vector<float> scales;
  if (support <= 3)
    return scales;
  const double span = std::log2 ((support - 1) / 2);
  for (int step = 1; step <= 128 && step * 8 <= std::min (r.width, r.height);
       step *= 2)
    {
      // magnification can place the filter beyond the finest knot
      const double size = (4 * step + 1) / frame.scale;
      const double octave
          = std::log2 (std::max (1., (size - 1) / (2 * std::numbers::sqrt2)));
      const float t = 1 - octave / span;
      if (t < 0)
        break;
      scales.push_back (t);
    }
  return scales;
}

extern const operation_spec atrous_spec
    = operation_definition<s>{ .label = N_ ("contrast equalizer"),
                               .model = color_model::lab,
                               .fields = _fields (),
                               .needs = _needs,
                               .memory = _memory,
                               .valid = _valid,
                               .order = 32,
                               .reading = reading_domain::summary,
                               .presets = _presets () };
}
