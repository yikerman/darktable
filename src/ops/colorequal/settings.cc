/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/colorequal/settings.h"
#include "ir/operation_definition.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace dt::ops
{
using s = colorequal_settings;
using v = colorequal_view;
using std::numbers::pi;

s::table
s::interpolate (int channel) const
{
  const bool hue = channel == 0;
  const double smoothing = pi / (hue ? smoothing_hue : 1);
  const int terms = std::ceil (3 * std::sqrt (smoothing));
  std::array<double, 24> coefficient{};
  for (int i = 0; i < terms; ++i)
    coefficient[i] = std::exp (-i * i / smoothing);
  const auto basis = [&] (double angle)
    {
      double sum = 0;
      for (int i = 0; i < terms; ++i)
        sum += coefficient[i] * std::cos (i * angle);
      return std::exp (sum);
    };

  // equally spaced nodes give a symmetric circulant interpolation matrix.
  // its inverse is diagonal in the same Fourier basis
  constexpr double step = pi / 4;
  std::array<double, 8> lambda{};
  for (int k = 0; k < 8; ++k)
    {
      double eigenvalue = 0;
      for (int j = 0; j < 8; ++j)
        eigenvalue += basis (j * step) * std::cos (k * j * step);
      for (int i = 0; i < 8; ++i)
        for (int j = 0; j < 8; ++j)
          {
            const double value = hue ? curves[channel][j] * pi / 180
                                     : 1. + curves[channel][j];
            lambda[i]
                += value * std::cos (k * (i - j) * step) / (8 * eigenvalue);
          }
    }
  table result{};
  // rotation by one node translates the sampled basis by 64 bins
  std::array<double, 512> radial{};
  for (int i = 0; i < 512; ++i)
    radial[i] = basis (i * pi / 256 - pi - (20 + hue_shift) * pi / 180);
  for (int i = 0; i < 512; ++i)
    {
      double value = 0;
      for (int j = 0; j < 8; ++j)
        value += lambda[j] * radial[(512 + i - 64 * j) % 512];
      result[i] = hue ? value : std::max (0., value);
    }
  return result;
}

s::nodes
s::weights (float degrees) const
{
  nodes w{};
  for (int k = 0; k < 8; ++k)
    {
      const float distance
          = std::remainder (degrees - hue_shift - 45 * k, 360.f) / 35;
      w[k] = std::exp (-.5f * distance * distance);
    }
  return w;
}

void
s::adjust (int channel, float degrees, float steps, bool weighted)
{
  const auto w = weights (degrees);
  const int nearest = int (std::lround ((degrees - hue_shift) / 45) + 8) % 8;
  const float limit = channel ? 1 : 180;
  for (int i = 0; i < 8; ++i)
    {
      const float weight = weighted ? w[i] : float (i == nearest);
      if (weight < .01f)
        continue;
      auto &value = curves[channel][i];
      value += steps * (channel ? .01f : 1.f) * weight;
      if (!weighted && !channel && std::abs (value) > 180)
        value = std::remainder (value, 360.f);
      value = std::clamp (value, -limit, limit);
    }
}

static std::vector<field<s>>
_fields ()
{
  std::vector<field<s>> fields{
    { .key = "hue_shift",
      .value = &s::hue_shift,
      .label = N_ ("node placement"),
      .min = -23,
      .max = 23,
      .digits = 0,
      .tooltip = N_ ("shift nodes to lower or higher hue"),
      .suffix = "°" },
    { .key = "white_level",
      .value = &s::white_level,
      .label = N_ ("white level"),
      .min = -2,
      .max = 16,
      .tooltip = N_ ("the white level set manually or via the picker "
                     "restricts brightness corrections\nto stay below the "
                     "defined level. the default is fine for most images"),
      .soft_max = 2,
      .suffix = N_ (" EV") },
    { .key = "smoothing_hue",
      .value = &s::smoothing_hue,
      .label = N_ ("hue curve"),
      .min = .05,
      .max = 2,
      .tooltip = N_ ("change for sharper or softer hue curve") },
    { .key = "use_filter",
      .value = &s::use_filter,
      .label = N_ ("use guided filter"),
      .tooltip = N_ ("restrict effect by using a guided filter based on hue "
                     "and saturation"),
      .hidden = true },
    { .key = "chroma_size",
      .value = &s::chroma_size,
      .label = N_ ("hue analysis radius"),
      .min = 1,
      .max = 10,
      .digits = 1,
      .tooltip
      = N_ ("set radius of the guided filter chroma analysis (hue).\nincrease "
            "if there is large local variance of hue or strong chroma noise"),
      .suffix = N_ (" px") },
    { .key = "threshold",
      .value = &s::threshold,
      .label = N_ ("saturation threshold"),
      .max = .3,
      .digits = 3,
      .display_scale = 100,
      .tooltip
      = N_ ("set saturation threshold for the guided filter.\n - decrease to "
            "allow changes in areas with low chromaticity\n - increase to "
            "restrict changes to higher chromaticities\n   increases contrast "
            "and avoids brightness changes in low chromaticity areas"),
      .suffix = "%" },
    { .key = "contrast",
      .value = &s::contrast,
      .label = N_ ("contrast"),
      .min = -1,
      .digits = 3,
      .tooltip
      = N_ ("set saturation contrast for the guided filter.\n - increase to "
            "favor sharp transitions between saturations leading to higher "
            "contrast\n - decrease for smoother transitions") },
    { .key = "param_size",
      .value = &s::param_size,
      .label = N_ ("effect radius"),
      .min = 1,
      .max = 128,
      .digits = 1,
      .tooltip = N_ ("set radius of applied parameters for the guided filter"),
      .suffix = N_ (" px") }
  };
  constexpr std::array labels{ N_ ("red"),      N_ ("orange"), N_ ("yellow"),
                               N_ ("green"),    N_ ("cyan"),   N_ ("blue"),
                               N_ ("lavender"), N_ ("magenta") };
  for (int c = 0; c < 3; ++c)
    for (int i = 0; i < 8; ++i)
      fields.push_back ({ .key = s::keys[c][i],
                          .value = [c, i] (auto &p) -> auto &
                            { return p.curves[c][i]; },
                          .label = labels[i],
                          .min = c ? -1. : -180.,
                          .max = c ? 1. : 180.,
                          .display_scale = c ? 100. : 1.,
                          .suffix = c ? "%" : "°" });
  return fields;
}

static input_area
_needs (const s &p, const operation_frame &frame, output_area window)
{
  // both Deriche passes propagate to the far end of each scan line
  return p.use_filter ? frame.bounds : next (window);
}

static operation_memory
_memory (const s &p, const operation_frame &frame)
{
  // peak guided fit includes HSB, changes, guide means, a six-channel
  // affine model and both scans with two extra seed rows each
  const auto side
      = std::size_t (std::max (frame.bounds.width, frame.bounds.height));
  return { .bytes_per_pixel = (p.use_filter ? 40u : 4u) * sizeof (float),
           .fixed_bytes
           = (8193 + 4 * 512 + 16 * std::size_t (frame.bounds.width)
              + (p.use_filter ? 24 : 4) * side)
             * sizeof (float),
           .managed_bytes_per_pixel = 4 * sizeof (float) };
}

extern const operation_spec colorequal_spec = operation_definition<s>{
  .label = N_ ("color equalizer"),
  .model = color_model::rgb,
  .fields = _fields (),
  .needs = _needs,
  .memory = _memory,
  .order = 41.2,
  .presets
  = { { N_ ("bleach bypass"),
        { .curves
          = { { { 15.46f, 0, -2.21f, 28.72f, 16.57f },
                { -.2215f, -.1772f, -.3861f, -.3924f, -.4557f, -.4177f,
                  -.2468f, -.2532f },
                { -.25f, -.25f, -.25f, -.35f, -.35f, -.25f, -.25f, -.25f } } },
          .threshold = 0 } },
      { N_ ("Kodachrome 64 like"),
        { .curves
          = { { { -2.2f, -17.56f, -3.29f, 32.93f, 14.27f, 6.59f, -7.68f },
                { .239f, .0377f, -.1761f, -.1635f, -.0126f, .0126f, 0,
                  .1384f },
                { -.0063f, .1824f, -.195f, -.239f, -.2453f, .0377f, -.1572f,
                  -.1384f } } },
          .threshold = .193f,
          .contrast = -.345f,
          .param_size = 19 } },
      { N_ ("Kodak Portra 400 like"),
        { .curves
          = { { { 9.88f, -4.39f, 15.37f, 8.78f, 2.2f, -19.76f, -3.29f },
                { .0692f, .0503f },
                { .0881f, .0629f, .0629f, -.1069f, -.1069f, -.1006f,
                  -.0189f } } },
          .hue_shift = -23,
          .threshold = .199f,
          .contrast = -.375f } },
      { N_ ("teal & orange"),
        { .curves = { { { 15.37f, -24.15f, 75.74f, 42.81f, 2.2f, -36.22f, 2.2f,
                          42.81f },
                        { .1572f, -.0063f, -.327f, -.0377f, 0, .0126f },
                        {} } },
          .smoothing_hue = .52f,
          .threshold = .184f,
          .contrast = -.3f } } },
  .view = parameters<v> ({ { .key = "channel",
                             .value = &v::channel,
                             .label = N_ ("channel"),
                             .max = 2,
                             .step = 1 },
                           { .key = "weighting",
                             .value = &v::weighting,
                             .label = N_ ("weighting function") } })
};
}
