/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/profile_gamma/settings.h"
#include "ir/operation_definition.hpp"
#include "runtime/analysis.h"

#include <algorithm>
#include <cmath>

namespace dt::ops
{
using s = profile_gamma_settings;
static constexpr double gray_min = .1, gray_max = 100, black_limit = 16,
                        range_min = .01, range_max = 32, safety_limit = 100;

static float
_black (float value)
{
  return std::clamp<float> (value, -black_limit, black_limit);
}

static float
_range (float value)
{
  return std::clamp<float> (value, range_min, range_max);
}

static void
_rebase (s &p)
{
  p.original_range = p.original_black = p.original_safety = 0;
}

static float
_gain (float safety, float original)
{
  return (100 + safety) / (100 + original);
}

static void
_scale (s &p, float safety)
{
  if (p.original_range == 0)
    {
      p.original_black = p.shadows_range;
      p.original_range = p.dynamic_range;
      // a manual interval at zero gain has no inverse. use it at neutral
      p.original_safety
          = p.security_factor == -safety_limit ? 0 : p.security_factor;
    }
  const auto gain = _gain (safety, p.original_safety);
  p.shadows_range = _black (p.original_black * gain);
  p.dynamic_range = _range (p.original_range * gain);
  p.security_factor = safety;
  if (safety == p.original_safety)
    _rebase (p);
}

static void
_couple (operation_values &values, const operation_fields &changes)
{
  auto p = values.as<s> ();
  if (changes.contains ("shadows_range") || changes.contains ("dynamic_range"))
    _rebase (p);
  else if (const auto it = changes.find ("security_factor");
           it != changes.end ())
    {
      if (const auto *safety = std::get_if<float> (&it->second);
          safety && *safety != p.security_factor)
        _scale (p, *safety);
    }
  values = p;
}

void
pick_levels (s &p, profile_pick target, const picker_values &v)
{
  if (target == profile_pick::gray || target == profile_pick::levels)
    p.grey_point = std::clamp<float> (100 * std::ranges::max (v.mean),
                                      gray_min, gray_max);
  if (target == profile_pick::gray)
    return;
  _rebase (p);
  const auto stops = [&] (const auto &sample)
    {
      const auto signal = std::ranges::max (sample) / (p.grey_point / 100);
      return std::log2 (std::max (signal, 0x1p-16f));
    };
  const float factor = _gain (p.security_factor, 0);
  if (target == profile_pick::black)
    p.shadows_range = _black (stops (v.minimum) * factor);
  else if (target == profile_pick::range)
    p.dynamic_range = _range (stops (v.maximum) * factor - p.shadows_range);
  else
    {
      const float black = stops (v.minimum), range = stops (v.maximum) - black;
      // scale the measured interval before limiting it, even on flat samples
      p.shadows_range = _black (black * factor);
      p.dynamic_range = _range (range * factor);
      // if neutral is outside the sliders, anchor the adjustment at the
      // picked interval instead. at zero gain only neutral is recoverable
      if (p.security_factor != 0
          && (factor == 0
              || (_black (black) == black && _range (range) == range)))
        {
          p.original_black = _black (black);
          p.original_range = _range (range);
        }
    }
}

static constexpr s
_generic (float range)
{
  return { .linear = 0,
           .gamma = 0,
           .shadows_range = -.75f * range,
           .dynamic_range = range };
}

extern const operation_spec profile_gamma_spec = operation_definition<s>{
  .label = N_ ("unbreak input profile"),
  .model = color_model::rgb,
  .fields
  = { { .key = "mode",
        .value = &s::mode,
        .label = N_ ("mode"),
        .choices = { N_ ("logarithmic"), N_ ("gamma") },
        .tooltip = N_ ("tone mapping method") },
      { .key = "linear",
        .value = &s::linear,
        .label = N_ ("linear"),
        .digits = 4,
        .tooltip = N_ ("linear part") },
      { .key = "gamma",
        .value = &s::gamma,
        .label = N_ ("gamma"),
        .digits = 4,
        .tooltip = N_ ("gamma exponential factor") },
      { .key = "grey_point",
        .value = &s::grey_point,
        .label = N_ ("middle gray luma"),
        .min = gray_min,
        .max = gray_max,
        .tooltip = N_ ("adjust to match the average luma of the subject"),
        .suffix = "%" },
      { .key = "shadows_range",
        .value = &s::shadows_range,
        .label = N_ ("black relative exposure"),
        .min = -black_limit,
        .max = black_limit,
        .tooltip
        = N_ ("number of stops between middle gray and pure black\nthis "
              "is a reading a light meter would give you on the scene"),
        .soft_max = 0,
        .suffix = " EV" },
      { .key = "dynamic_range",
        .value = &s::dynamic_range,
        .label = N_ ("dynamic range"),
        .min = range_min,
        .max = range_max,
        .tooltip
        = N_ ("number of stops between pure black and pure white\nthis "
              "is a reading a light meter would give you on the scene"),
        .soft_min = .5,
        .soft_max = 16,
        .suffix = " EV" },
      { .key = "security_factor",
        .value = &s::security_factor,
        .label = N_ ("safety factor"),
        .min = -safety_limit,
        .max = safety_limit,
        .tooltip
        = N_ ("increase or decrease the computed dynamic range\nthis is "
              "useful when noise distorts the measurement"),
        .suffix = "%" },
      { .key = "original_black",
        .value = &s::original_black,
        .label = N_ ("original black"),
        .min = -black_limit,
        .max = black_limit,
        .hidden = true },
      { .key = "original_range",
        .value = &s::original_range,
        .label = N_ ("original range"),
        .max = range_max,
        .hidden = true },
      { .key = "original_safety",
        .value = &s::original_safety,
        .label = N_ ("original safety"),
        .min = -safety_limit,
        .max = safety_limit,
        .hidden = true } },
  .valid =
      [] (const s &p)
    {
      if (p.original_range == 0)
        return p.original_black == 0 && p.original_safety == 0;
      if (p.original_range < float (range_min)
          || p.original_safety == -safety_limit)
        return false;
      auto projected = p;
      _scale (projected, p.security_factor);
      return projected == p;
    },
  .order = 26,
  .presets = { { N_ ("08 EV dynamic range (generic)"), _generic (8) },
               { N_ ("10 EV dynamic range (generic)"), _generic (10) },
               { N_ ("12 EV dynamic range (generic)"), _generic (12) },
               { N_ ("14 EV dynamic range (generic)"), _generic (14) },
               { N_ ("16 EV dynamic range (generic)"), _generic (16) } },
  .instances = instance_policy::single,
  .input_transfer = true,
  .couple = _couple
};
}
