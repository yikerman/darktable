/*
    This file is part of darktable,
    Copyright (C) 2020-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/channelmixerrgb/settings.h"

#include <cmath>
#include <limits>
#include <numbers>
#include <utility>

namespace dt::ops::calibration
{
using lamp = scene_illuminant;

// CIE daylight and Planckian loci from common/illuminants.h:139-180
static xy
_locus (float t, bool daylight)
{
  if (daylight && t >= 4000)
    {
      const float x
          = t <= 7000
                ? ((-4.6070e9f / t + 2.9678e6f) / t + 99.11f) / t + .244063f
                : ((-2.0064e9f / t + 1.9018e6f) / t + 247.48f) / t + .237040f;
      return { x, (-3 * x + 2.87f) * x - .275f };
    }
  const float x
      = t <= 4000
            ? ((-.2661239e9f / t - .2343589e6f) / t + 877.6956f) / t + .179910f
            : ((-3.0258469e9f / t + 2.1070379e6f) / t + 222.6347f) / t
                  + .240390f;
  const float y
      = t <= 2222   ? ((-1.1063814f * x - 1.3481102f) * x + 2.18555832f) * x
                          - .20219683f
        : t <= 4000 ? ((-.9549476f * x - 1.37418593f) * x + 2.09137015f) * x
                          - .16748867f
                    : ((3.081758f * x - 5.8733867f) * x + 3.75112997f) * x
                          - .37001483f;
  return { x, y };
}

xy
light (const channelmixerrgb_settings &p)
{
  constexpr std::array fluorescent{
    xy{ 0.31310f, 0.33727f }, xy{ 0.37208f, 0.37529f },
    xy{ 0.40910f, 0.39430f }, xy{ 0.44018f, 0.40329f },
    xy{ 0.31379f, 0.34531f }, xy{ 0.37790f, 0.38835f },
    xy{ 0.31292f, 0.32933f }, xy{ 0.34588f, 0.35875f },
    xy{ 0.37417f, 0.37281f }, xy{ 0.34609f, 0.35986f },
    xy{ 0.38052f, 0.37713f }, xy{ 0.43695f, 0.40441f }
  };
  constexpr std::array led{ xy{ 0.4560f, 0.4078f }, xy{ 0.4357f, 0.4012f },
                            xy{ 0.3756f, 0.3723f }, xy{ 0.3422f, 0.3502f },
                            xy{ 0.3118f, 0.3236f }, xy{ 0.4474f, 0.4066f },
                            xy{ 0.4557f, 0.4211f }, xy{ 0.4560f, 0.4548f },
                            xy{ 0.3781f, 0.3775f } };
  switch (p.illuminant)
    {
    case lamp::pipeline:
      return { .34567f, .3585f };
    case lamp::incandescent:
      return { .44757f, .40745f };
    case lamp::equal_energy:
      return { 1.f / 3, 1.f / 3 };
    case lamp::fluorescent:
      return fluorescent[p.fluorescent];
    case lamp::led:
      return led[p.led];
    case lamp::daylight:
    case lamp::black_body:
      {
        auto [x, y] = _locus (p.temperature, p.illuminant == lamp::daylight);
        // temperature.c:426-431 scales Y alone
        const float sum = 1 - y + y / p.tint;
        return { x / sum, y / p.tint / sum };
      }
    case lamp::manual:
    case lamp::custom:
    case lamp::as_shot:
      return { p.x, p.y };
    }
  std::unreachable ();
}

// L* is fixed at 100 in the illuminant controls, unlike the Lab spot
constexpr float white_u = .20915914598542354f, white_v = .488075320769787f;
constexpr float degree = std::numbers::pi_v<float> / 180;
polar
coordinates (xy white)
{
  const auto [x, y] = white;
  const float d = -2 * x + 12 * y + 3;
  const float u = 4 * x / d - white_u, v = 9 * y / d - white_v;
  const float h = std::atan2 (v, u) / degree;
  return { h < 0 ? h + 360 : h, 1300 * std::hypot (u, v) };
}
xy
chromaticity (polar control)
{
  const float h = control.hue * degree, r = control.chroma / 1300;
  const float u = white_u + r * std::cos (h), v = white_v + r * std::sin (h);
  const float d = 6 * u - 16 * v + 12;
  return { 9 * u / d, 4 * v / d };
}

static xy
_uv (xy white)
{
  auto [x, y] = white;
  const float d = 12 * y - 1.882f * x + 2.9088f;
  return { (5.5932f * x + 1.9116f * y) / d, 7.8972f * y / d };
}

estimate
correlated_temperature (xy white)
{
  const auto [x, y] = white;
  const float n = (x - .3366f) / (y - .1735f);
  float t = -949.86315f + 6253.80338f * std::exp (-n / .92159f)
            + 28.70599f * std::exp (-n / .20039f)
            + .00004f * std::exp (-n / .07125f);
  if (t > 1667 && t < 3000)
    {
      float best = std::numeric_limits<float>::max ();
      for (int i = 0; i < 65536; ++i)
        {
          const float step = i / 65535.f;
          const float candidate = 1667 + 23333 * step * step * step * step;
          const auto [a, b] = _locus (candidate, true);
          const float distance = (a - x) * (a - x) + (b - y) * (b - y);
          if (distance < best)
            {
              best = distance;
              t = candidate;
            }
        }
    }
  if (!(t > 1667 && t < 25000))
    return { 0, lamp::manual };
  const auto [u, v] = _uv (white);
  const auto distance = [&] (bool d)
    {
      const auto [a, b] = _uv (_locus (t, d));
      return std::hypot (a - u, b - v);
    };
  const float sun = distance (true), planck = distance (false);
  return { t, std::min (sun, planck) >= .005f ? lamp::manual
              : planck < sun                  ? lamp::black_body
                                              : lamp::daylight };
}
}
