/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "settings.h"
#include "ir/operation_definition.hpp"

#include <algorithm>
#include <cmath>

namespace dt::ops
{
namespace
{
bool
_valid (const lowlight_settings &p)
{
  const auto &x = p.transition_x;
  // the grab offset can move a weight beyond the plot before sampling clips it
  return x.front () == 0 && x.back () == 1
         && std::ranges::adjacent_find (x, std::greater_equal{}) == x.end ()
         && std::ranges::all_of (p.transition_y,
                                 [] (float y) { return y >= -1 && y <= 2; });
}
}

lowlight_curve::lowlight_curve (const lowlight_settings &p)
    : x (p.transition_x), y (p.transition_y)
{
  // equal-height outer knots provide the endpoint slopes without extending
  // the part of the curve sampled by the graph or processing
  slope[0] = (y[1] - y[0]) / (1.f + x[1] - x[4]);
  for (std::size_t i = 1; i + 1 < x.size (); ++i)
    slope[i] = (y[i + 1] - y[i - 1]) / (double (x[i + 1]) - x[i - 1]);
  slope[5] = (y[5] - y[4]) / (1.f + x[1] - x[4]);
}

float
lowlight_curve::operator() (float position) const
{
  const auto i = std::ranges::upper_bound (x, position) - x.begin () - 1;
  const auto left = std::min<std::ptrdiff_t> (i, x.size () - 2);
  const auto right = left + 1;
  const double h = double (x[right]) - x[left];
  const double t = (position - double (x[left])) / h;
  const double t2 = t * t, t3 = t2 * t;
  return float (std::clamp (
      (2 * t3 - 3 * t2 + 1) * y[left] + (t3 - 2 * t2 + t) * h * slope[left]
          + (-2 * t3 + 3 * t2) * y[right] + (t3 - t2) * h * slope[right],
      0., 1.));
}

float
lowlight_curve::sample (int i, int count) const
{
  return std::round ((*this) (float (i) / (count - 1))
                     * (lowlight_samples - 1))
         / lowlight_samples;
}

using s = lowlight_settings;
extern const operation_spec lowlight_spec = operation_definition<s>{
  .label = N_ ("lowlight vision"),
  .model = color_model::lab,
  .fields = { { .key = "blueness",
                .value = &s::blueness,
                .label = N_ ("blue shift"),
                .max = 100,
                .tooltip = N_ ("blueness in shadows"),
                .suffix = "%" },
              { .key = "transition_x",
                .value = &s::transition_x,
                .label = N_ ("transition positions"),
                .hidden = true },
              { .key = "transition_y",
                .value = &s::transition_y,
                .label = N_ ("transition weights"),
                .hidden = true } },
  .memory =
      [] (const s &, const operation_frame &)
    {
      return operation_memory{ .fixed_bytes
                               = lowlight_samples * sizeof (float) };
    },
  .valid = _valid,
  .order = 63,
  .presets
  = { { N_ ("daylight"), { .transition_y = { 1, 1, 1, 1, 1, 1 } } },
      { N_ ("indoor bright"),
        { .blueness = 30, .transition_y = { .6f, .8f, .95f, .98f, 1, 1 } } },
      { N_ ("indoor dark"),
        { .blueness = 40, .transition_y = { .05f, .2f, .4f, .7f, .92f, 1 } } },
      { N_ ("indoor dim"),
        { .blueness = 30, .transition_y = { .3f, .5f, .7f, .85f, .97f, 1 } } },
      { N_ ("night"),
        { .blueness = 50, .transition_y = { 0, 0, 0, 0, 0, 0 } } },
      { N_ ("night street"),
        { .blueness = 30, .transition_y = { 0, .15f, .35f, .8f, .97f, 1 } } },
      { N_ ("night street dark"),
        { .blueness = 40,
          .transition_x = { 0, .15f, .4f, .6f, .8f, 1 },
          .transition_y = { 0, .02f, .05f, .2f, .55f, 1 } } },
      { N_ ("night street lit"),
        { .blueness = 30, .transition_y = { 0, .45f, .75f, .93f, .99f, 1 } } },
      { N_ ("twilight"),
        { .blueness = 50,
          .transition_y = { .07f, .1f, .18f, .35f, .75f, 1 } } } }
};
}
