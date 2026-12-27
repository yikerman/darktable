/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/filmicrgb/settings.h"
#include <algorithm>
#include <cmath>

namespace dt::ops
{
float
filmicrgb_settings::gray () const
{
  return custom_grey ? std::max (.001f, grey_point_source) / 100 : .1845f;
}

static void
_power (filmicrgb_settings &p)
{
  p.output_power = std::clamp (
      std::log (p.grey_point_target / 100)
          / std::log (-p.black_point_source
                      / (p.white_point_source - p.black_point_source)),
      1.f, 10.f);
}

filmicrgb_settings
scene_filmic (float camera_bias)
{
  filmicrgb_settings p;
  const float exposure = .7f - camera_bias;
  p.black_point_source += .5f * exposure;
  p.white_point_source += .8f * exposure;
  _power (p);
  return p;
}

void
filmicrgb_settings::changed (std::string_view key,
                             const filmicrgb_settings &before)
{
  if (key == "reconstruct_threshold" || key == "reconstruct_feather")
    enable_highlight_reconstruction = true;
  if (key == "security_factor")
    {
      const float ratio
          = (100 + security_factor) / (100 + before.security_factor);
      white_point_source
          = std::clamp (before.white_point_source * ratio, .1f, 16.f);
      black_point_source
          = std::clamp (before.black_point_source * ratio, -16.f, -.1f);
    }
  else if (key == "grey_point_source")
    {
      const float shift = std::log2 (before.gray () / gray ());
      white_point_source
          = std::clamp (before.white_point_source + shift, .1f, 16.f);
      black_point_source
          = std::clamp (before.black_point_source - shift, -16.f, -.1f);
    }
  else if (key != "black_point_source" && key != "white_point_source"
           && key != "auto_hardness")
    return;
  if (auto_hardness)
    _power (*this);
}

void
filmicrgb_settings::tune (filmic_pick pick, float mid, float low, float high)
{
  if (pick == filmic_pick::gray
      || (pick == filmic_pick::levels && custom_grey))
    {
      const auto before = *this;
      grey_point_source = std::clamp (50 * mid, .001f, 100.f);
      changed ("grey_point_source", before);
    }
  const auto ev = [&] (float v)
    {
      return std::log2 (std::max (v, 0.f)
                        / std::max (.00001f, grey_point_source / 100));
    };
  const float scale = 1 + security_factor / 100;
  if (pick == filmic_pick::white || pick == filmic_pick::levels)
    white_point_source
        = std::min (16.f, scale * std::clamp (ev (high), 1.f, 16.f));
  if (pick == filmic_pick::black || pick == filmic_pick::levels)
    black_point_source
        = std::max (-16.f, scale * std::clamp (ev (low), -16.f, -1.f));
  _power (*this);
}

filmic_spline
prepare_filmic (const filmicrgb_settings &p)
{
  filmic_spline curve{};
  const float range = p.white_point_source - p.black_point_source;
  const float x = curve.pivot = -p.black_point_source / range;
  const auto display
      = [&] (float v) { return std::pow (v / 100, 1 / p.output_power); };
  curve.black = std::min (p.black_point_target, p.grey_point_target) / 100;
  curve.white = std::max (p.white_point_target, p.grey_point_target) / 100;
  const float lo = display (curve.black * 100),
              hi = display (curve.white * 100);
  const float y = display (p.custom_grey ? p.grey_point_target : 18.45f);
  constexpr float margin = .01f;
  const float slope
      = p.contrast * range
        / (8 * p.output_power * std::pow (y, p.output_power - 1));
  const float minimum
      = std::max ({ 1.f, (y - lo) / x, (hi - y) / (1 - x) }) + margin;
  const float g = curve.slope = std::min (100.f, std::max (slope, minimum));
  curve.clamped = g != slope;
  curve.intercept = y - g * x;
  const float inset = margin * (hi - lo);
  const float left = (lo + inset - curve.intercept) / g,
              right = (hi - inset - curve.intercept) / g;
  const float width = p.latitude / 100;
  const float shift
      = p.balance / 50 * width * (p.balance > 0 ? right - x : x - left);
  curve.toe = std::clamp (std::max (left, std::lerp (x, left, width) - shift),
                          0.f, 1.f);
  curve.shoulder = std::clamp (
      std::min (right, std::lerp (x, right, width) - shift), curve.toe, 1.f);
  // local coordinate t runs from the join to the endpoint. matching the
  // line through second order leaves only cubic and quartic terms
  const auto fit = [&] (int i, filmic_curve type, float knot, float end)
    {
      const float d = g * (i - knot),
                  rise = end - (g * knot + curve.intercept);
      if (type == filmic_curve::safe && rise != 0 && d / rise > 1)
        {
          const float ratio = d / rise;
          curve.b[i]
              = .5f * (ratio - 1 + std::sqrt ((ratio - 1) * (ratio + 3)));
          curve.a[i] = ratio - 1 / (1 + curve.b[i]);
        }
      else if (type == filmic_curve::hard)
        {
          curve.a[i] = 4 * rise - 3 * d;
          curve.b[i] = 2 * d - 3 * rise;
        }
      else if (type == filmic_curve::soft)
        curve.a[i] = rise - d;
    };
  fit (0, p.shadows, curve.toe, lo);
  fit (1, p.highlights, curve.shoulder, hi);
  return curve;
}
}
