/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/agx/curve.h"
#include <algorithm>
#include <cmath>

namespace dt::ops
{
constexpr float epsilon = 1e-6f;

void
agx_settings::set_range (float low, float high)
{
  const float pivot = pivot_ev ();
  black_ev = std::clamp (low, -20.f, -.1f);
  white_ev = std::clamp (high, .1f, 20.f);
  pivot_x = std::clamp ((pivot - black_ev) / range (), 0.f, 1.f);
}

float
agx_compensation (float gamma, float pivot)
{
  // keep the derivative after linearization fixed as gamma changes
  const auto derivative = [pivot] (float g)
    {
      return g * std::pow (std::max (epsilon, std::pow (pivot, 1 / g)), g - 1);
    };
  return derivative (gamma) / derivative (2.2f);
}

static double
_scale (double projected, double rise, double power)
{
  // set the asymptote so the sigmoid reaches the endpoint (agx.c:496-541)
  const double base = std::pow (rise, -power) - std::pow (projected, -power);
  return std::min (1e9,
                   std::pow (std::max (double (epsilon), base), -1 / power));
}

static agx_segment
_segment (float x, float y, float slope, float end, float ratio, float power,
          bool toe)
{
  const float direction = toe ? -1.f : 1.f;
  const float join
      = std::clamp (x + ratio * (end - y) / slope, epsilon, 1 - epsilon);
  const float height = y + slope * (join - x);
  const float run = toe ? join : 1 - join;
  const float rise = std::max (epsilon, direction * (end - height));
  const float projected = slope * run;
  const float exponent = projected / rise;
  const bool fallback = exponent < 1;
  const double scale = direction * _scale (projected, rise, power);
  return { join,
           height,
           float (scale),
           power,
           float (height + scale),
           fallback,
           fallback ? rise / std::pow (run, exponent) : 0,
           exponent };
}

agx_curve::agx_curve (const agx_settings &p, float peak_ratio)
{
  const float x = std::clamp (p.pivot_x, epsilon, 1 - epsilon);
  gamma = p.auto_gamma && p.pivot_y > 0
              ? std::clamp (std::log2 (p.pivot_y) / std::log2 (x), .01f, 100.f)
              : p.gamma;
  const auto pivot = std::clamp (p.pivot_y, p.black, p.white);
  const float y = std::pow (pivot, 1 / gamma);
  black = std::pow (p.black, 1 / gamma);
  white = std::pow (p.white, 1 / gamma);
  // at zero output the linearization derivative can underflow
  slope = p.contrast * (p.range () / 16.5f)
          / std::max (1e-12f, agx_compensation (gamma, pivot));
  headroom = std::max (1.f, peak_ratio);
  const float power = p.shoulder_power * std::pow (headroom, std::log10 (2.f));
  toe = _segment (x, y, slope, black, p.below, std::max (.01f, p.toe_power),
                  true);
  shoulder = _segment (x, y, slope, white, p.above,
                       std::clamp (power, .01f, 10.f), false);
  intercept = toe.y - slope * toe.x;
  if (headroom > 1)
    {
      const double log_pivot
          = std::log2 (double (std::clamp (p.pivot_y, epsilon, .99f)));
      log_min = log_pivot - 20;
      const double dx = log_pivot / log_min;
      const double dy = (log_pivot - std::log2 (double (headroom))) / log_min;
      pivot_x = 1 - dx;
      pivot_y = 1 - dy;
      hdr_toe = -_scale (pivot_x, pivot_y, 3);
      hdr_shoulder = -dx * dy / (dy - dx);
    }
}

float
agx_curve::graph (float x) const
{
  const auto sigmoid = [] (float u, float scale, float power)
    { return u / std::pow (1.f + std::pow (u / scale, power), 1.f / power); };
  float y = slope * x + intercept;
  if (x < toe.x || x > shoulder.x)
    {
      const bool low = x < toe.x;
      const auto &s = low ? toe : shoulder;
      if (s.fallback)
        {
          const auto rise
              = s.coefficient * std::pow (low ? x : 1 - x, s.exponent);
          y = low ? black + rise : white - rise;
        }
      else
        {
          const float u = slope * (x - s.x);
          const double t = u / s.scale;
          y = t > 1 ? s.asymptote
                          + s.scale
                                * std::expm1 (
                                    -std::log1p (std::pow (t, -s.power))
                                    / s.power)
                    : s.y + sigmoid (u, s.scale, s.power);
        }
    }
  y = std::clamp (y, black, white);
  if (headroom == 1 || y == 0)
    return y;
  const float u
      = std::clamp (
            1 - std::log2 (std::max (std::pow (y, gamma), 1e-12f)) / log_min,
            0.f, 1.f)
        - pivot_x;
  const float log_y = pivot_y
                      + (u < 0 ? sigmoid (u, hdr_toe, 3)
                               : hdr_shoulder * u / (hdr_shoulder + u));
  return std::exp2 (log_min * (1 - log_y) / gamma);
}
}
