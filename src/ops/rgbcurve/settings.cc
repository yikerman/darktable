/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "settings.h"
#include "ir/curve.h"
#include <cmath>
#include <stdexcept>

namespace dt::ops
{
namespace
{
using s = rgbcurve_settings;
constexpr auto cubic = interpolation::cubic_spline;

double
_linear (double x)
{
  const double f = (100 * x + 16) / 116;
  return x > .08 ? f * f * f : x * 2700 / 24389;
}

std::vector<field<s>>
_fields ()
{
  std::vector<field<s>> fields{
    { .key = "curve_autoscale",
      .value = &s::mode,
      .label = N_ ("mode"),
      .choices
      = { N_ ("RGB, linked channels"), N_ ("RGB, independent channels") },
      .tooltip = N_ ("choose between linked and independent channels") },
    { .key = "compensate_middle_grey",
      .value = &s::compensate_middle_grey,
      .label = N_ ("compensate middle gray") },
    { .key = "preserve_colors",
      .value = &s::preserve_colors,
      .label = N_ ("preserve colors"),
      .choices = preserve_color_choices (),
      .tooltip = N_ ("method to preserve colors when applying contrast") }
  };
  constexpr std::array keys{ "red", "green", "blue" };
  constexpr std::array labels{ N_ ("red curve"), N_ ("green curve"),
                               N_ ("blue curve") };
  constexpr std::array types{ "red_interpolator", "green_interpolator",
                              "blue_interpolator" };
  for (std::size_t i = 0; i < keys.size (); ++i)
    {
      fields.push_back (
          { .key = keys[i],
            .value = curve_member<s> ([i] (auto &p) -> auto &
                                        { return p.channels[i].points; }),
            .label = labels[i],
            .hidden = true });
      auto choices = interpolation_choices ();
      if (i == 0)
        choices.push_back (N_ ("linear (chart)"));
      fields.push_back ({ .key = types[i],
                          .value = [i] (auto &p) -> auto &
                            { return p.channels[i].method; },
                          .label = N_ ("interpolation method"),
                          .choices = std::move (choices),
                          .hidden = true });
    }
  return fields;
}

std::vector<operation_definition<s>::preset>
_presets ()
{
  std::vector<operation_definition<s>::preset> result;
  s p;
  p.compensate_middle_grey = true;
  p.channels[1] = p.channels[2] = { { { 0, 0 },
                                      { .08, .08 },
                                      { .3, .3 },
                                      { .5, .5 },
                                      { .7, .7 },
                                      { .92, .92 },
                                      { 1, 1 } },
                                    cubic };
  auto &r = p.channels.front ();
  r = { { { 0, 0 },
          { .003862, .007782 },
          { .076613, .156182 },
          { .169355, .290352 },
          { .774194, .773852 },
          { 1, 1 } },
        cubic };
  result.push_back ({ N_ ("contrast | compression"), p });
  const auto contrast = [&] (const char *label, int level, double gamma)
    {
      r.points.clear ();
      for (const auto [x, offset] :
           std::array{ knot{ 0, 0 }, knot{ .08, -.02 }, knot{ .17, -.03 },
                       knot{ .5, 0 }, knot{ .83, .03 }, knot{ .92, .02 },
                       knot{ 1, 0 } })
        r.points.push_back (
            { std::pow (x, gamma), std::pow (x + offset * level, gamma) });
      result.push_back ({ label, p });
    };
  contrast (N_ ("linear (gamma 1.0)"), 0, 1);
  contrast (N_ ("contrast | medium (linear)"), 1, 1);
  contrast (N_ ("contrast | high (linear)"), 2, 1);
  contrast (N_ ("contrast | medium (gamma 2.2)"), 1, 2.2);
  contrast (N_ ("contrast | high (gamma 2.2)"), 2, 2.2);
  r.method = interpolation::monotone_hermite;
  const auto analytic = [&] (const char *label, auto fn)
    {
      r.points.clear ();
      for (double x : { 0., .08, .17, .5, .83, .92, 1. })
        r.points.push_back ({ x, fn (x) });
      result.push_back ({ label, p });
    };
  analytic (N_ ("non-contrast curve | gamma 2.0"),
            [] (double x) { return x * x; });
  analytic (N_ ("non-contrast curve | gamma 0.5"),
            [] (double x) { return std::sqrt (x); });
  analytic (N_ ("non-contrast curve | logarithm (base 2)"),
            [] (double x) { return std::log2 (1 + x); });
  analytic (N_ ("non-contrast curve | exponential (base 2)"),
            [] (double x) { return std::exp2 (x) - 1; });
  return result;
}

// the neutral axis of every linear working space has Y = R = G = B
double
_lightness (double linear)
{
  return linear > 216. / 24389 ? (116 * std::cbrt (linear) - 16) / 100
                               : linear * 24389 / 2700;
}
}

void
rgbcurve_settings::compensate (bool enable)
{
  if (compensate_middle_grey == enable)
    return;
  const auto convert = enable ? _lightness : _linear;
  for (auto &channel : channels)
    for (auto &point : channel.points)
      point = { convert (point.x), convert (point.y) };
  compensate_middle_grey = enable;
}

bool
rgbcurve_settings::supports_chart () const
{
  const auto &points = channels[0].points;
  return mode == rgbcurve_mode::linked && preserve_colors == 1
         && points.front () == knot{ 0, 0 } && points.back () == knot{ 1, 1 }
         && std::ranges::adjacent_find (
                points,
                [] (knot a, knot b) { return float (a.y) >= float (b.y); })
                == points.end ();
}

void
rgbcurve_settings::set_mode (rgbcurve_mode next)
{
  const auto identity = [] (const rgb_curve &curve)
    {
      return std::ranges::all_of (curve.points,
                                  [] (knot p) { return p.x == p.y; });
    };
  if (next == rgbcurve_mode::independent
      && channels[0].method == interpolation::linear)
    channels[0].method = interpolation::monotone_hermite;
  if (next != mode && next == rgbcurve_mode::independent
      && identity (channels[1]) && identity (channels[2]))
    channels[1] = channels[2] = channels[0];
  mode = next;
}

rgb_curve
picked_curve (double low, double mean, double high, double increment)
{
  rgb_curve curve;
  auto &points = curve.points;
  const auto add = [&] (double x, double y)
    {
      const knot next{ float (std::clamp (x, 0., 1.)),
                       float (std::clamp (y, 0., 1.)) };
      const auto slot
          = std::ranges::lower_bound (points, next.x, {}, &knot::x);
      if (slot->x != next.x)
        points.insert (slot, next);
    };
  add (low, low);
  add (mean - increment, mean + increment);
  add (high, high);
  if (points.size () == 5)
    add ((points[1].x + points[3].x) / 2 - increment,
         (points[1].y + points[3].y) / 2 + increment);
  return curve;
}

rgbcurve_settings
chart_rgbcurve (std::span<const float> tone)
{
  if (tone.empty () || tone.size () % 2)
    throw std::invalid_argument ("missing chart curve");
  s p;
  auto &r = p.channels[0];
  r = { {}, interpolation::linear };
  for (std::size_t i = 0; i < tone.size (); i += 2)
    r.points.push_back ({ tone[i], tone[i + 1] });
  if (!valid_curve (r.points) || !p.supports_chart ())
    throw std::invalid_argument ("invalid chart curve");
  return p;
}

extern const operation_spec rgbcurve_spec = operation_definition<s>{
  .label = N_ ("rgb curve"),
  .model = color_model::rgb,
  .fields = _fields (),
  .memory =
      [] (const s &p, const operation_frame &)
    {
      const auto floats
          = p.channels[0].method == interpolation::linear
                ? 2 * p.channels[0].points.size ()
                : 65536u * (p.mode == rgbcurve_mode::linked ? 1u : 3u);
      return operation_memory{ .fixed_bytes = floats * sizeof (float) };
    },
  .valid =
      [] (const s &p)
    {
      if (p.channels[0].method == interpolation::linear
          && !p.supports_chart ())
        return false;
      if (!p.compensate_middle_grey)
        return true;
      auto linear = p;
      linear.compensate (false);
      return std::ranges::all_of (linear.channels, valid_curve,
                                  &rgb_curve::points);
    },
  .order = 42,
  .reading = reading_domain::complete_input,
  .presets = _presets ()
};
}
