/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "dt_hl_harmony_palette_cpu.h"
#include "dt_hl_harmony_pick_cpu.h"
#include "kernels/colorharmonizer.h"
#include "kernels/colorharmonizer_smooth.h"
#include "kernels/harmony_histogram.h"
#include "ops/colorharmonizer/palette.h"
#include "runtime/gamut.h"
#include "runtime/gaussian.h"
#include "runtime/matrix.h"
#include "runtime/operation.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace dt::ops
{
namespace
{
constexpr float white = 2.098883786377f / (1.f + 1.12426773749357f);
constexpr int hue_steps = 720;
using hue_table = std::array<float, hue_steps>;

constexpr std::array<harmony_nodes, 9> sectors = { {
    { { 0 }, 1 },
    { { -1, 0, 1 }, 3 },
    { { -1, 0, 1, 6 }, 4 },
    { { 0, 6 }, 2 },
    { { 0, 5, 7 }, 3 },
    { { -1, 1 }, 2 },
    { { 0, 4, 8 }, 3 },
    { { -1, 1, 5, 7 }, 4 },
    { { 0, 3, 6, 9 }, 4 },
} };

float
_wrap (float turns)
{
  return turns - std::floor (turns);
}

float
_distance (float lhs, float rhs)
{
  const float d = std::abs (lhs - rhs);
  return std::min (d, 1.f - d);
}

auto
_colors (float *hue, int size)
{
  Halide::Runtime::Buffer<float> input (hue, size), output (size, 10);
  if (dt_hl_harmony_palette_cpu (input.raw_buffer (), output.raw_buffer ()))
    throw std::runtime_error ("cannot prepare harmony colors");
  return output;
}

struct hue_conversion
{
  hue_table ryb, ucs;
};

hue_conversion
_conversion ()
{
  hue_table input;
  for (int i = 0; i < hue_steps; ++i)
    input[i] = float (i) / hue_steps;
  const auto colors = _colors (input.data (), hue_steps);
  hue_conversion result;
  for (int i = 0; i < hue_steps; ++i)
    result.ryb[i] = colors (i, 9);

  // the inverse uses the pinned reference's nearest match on the half-degree
  // grid
  for (int i = 0; i < hue_steps; ++i)
    {
      const auto match = std::ranges::min_element (
          result.ryb, {},
          [target = input[i]] (float h) { return _distance (h, target); });
      result.ucs[i] = input[match - result.ryb.begin ()];
    }
  return result;
}

const hue_conversion &
_hues ()
{
  static const auto conversion = _conversion ();
  return conversion;
}

float
_interpolate (const hue_table &table, float turns)
{
  const float pos = _wrap (turns) * hue_steps;
  const int whole = int (pos);
  const float a = table[whole % hue_steps], b = table[(whole + 1) % hue_steps];
  const float delta = b - a;
  return _wrap (a + (pos - whole) * (delta - std::round (delta)));
}

float
_falloff (int count, float width)
{
  const float sigma = .5f * width / count;
  return 1.f / (2.f * sigma * sigma);
}
}

float
harmony_to_ryb (float ucs)
{
  return _interpolate (_hues ().ryb, ucs);
}

float
harmony_to_ucs (float ryb)
{
  return _interpolate (_hues ().ucs, ryb);
}

std::array<std::array<float, 3>, 3>
harmony_colors (float ucs)
{
  const auto colors = _colors (&ucs, 1);
  return { { { colors (0, 0), colors (0, 1), colors (0, 2) },
             { colors (0, 3), colors (0, 4), colors (0, 5) },
             { colors (0, 6), colors (0, 7), colors (0, 8) } } };
}

harmony_nodes
sector_angles (wheel_rule rule)
{
  pre (rule.rule != harmony_rule::custom && rule.rotation >= 0
       && rule.rotation < 360);
  auto result = sectors[std::size_t (rule.rule)];
  for (int i = 0; i < result.count; ++i)
    result.hue[i] = _wrap (rule.rotation / 360.f + result.hue[i] / 12.f);
  return result;
}

harmony_guide
harmony_to_guide (const colorharmonizer_settings &p)
{
  if (p.rule != harmony_rule::custom)
    return wheel_rule{
      p.rule, int (std::round (harmony_to_ryb (p.anchor_hue) * 360.f)) % 360
    };
  harmony_nodes nodes{ p.custom_hue, p.num_custom_nodes };
  for (int i = 0; i < nodes.count; ++i)
    nodes.hue[i] = harmony_to_ryb (nodes.hue[i]);
  return wheel_nodes{ nodes };
}

harmony_nodes
palette_nodes (const colorharmonizer_settings &p)
{
  if (p.rule == harmony_rule::custom)
    return { p.custom_hue, p.num_custom_nodes };
  auto nodes = sector_angles (std::get<wheel_rule> (harmony_to_guide (p)));
  for (int i = 0; i < nodes.count; ++i)
    nodes.hue[i] = harmony_to_ucs (nodes.hue[i]);
  return nodes;
}

void
import_harmony (colorharmonizer_settings &p, const harmony_guide &guide)
{
  if (const auto *rule = std::get_if<wheel_rule> (&guide))
    {
      p.rule = rule->rule;
      p.anchor_hue = harmony_to_ucs (rule->rotation / 360.f);
    }
  if (const auto *custom = std::get_if<wheel_nodes> (&guide);
      custom && p.rule == harmony_rule::custom)
    for (int i = 0; i < std::min (p.num_custom_nodes, custom->nodes.count);
         ++i)
      p.custom_hue[i] = harmony_to_ucs (custom->nodes.hue[i]);
}

void
enter_custom (colorharmonizer_settings &p, const harmony_guide &guide)
{
  const auto active = std::get_if<wheel_rule> (&guide);
  auto nodes
      = active ? sector_angles (*active)
               : sector_angles (std::get<wheel_rule> (harmony_to_guide (p)));
  for (int i = 0; i < nodes.count; ++i)
    p.custom_hue[i] = harmony_to_ucs (nodes.hue[i]);
  if (nodes.count == 1)
    p.custom_hue[1] = p.custom_hue[0];
  p.num_custom_nodes = std::max (2, nodes.count);
  p.rule = harmony_rule::custom;
}

void
detect_harmony (colorharmonizer_settings &p, harmony_histogram histo)
{
  constexpr auto bins = int (std::tuple_size_v<harmony_histogram>);
  for (int pass = 0; pass < 3; ++pass)
    {
      const auto last = histo;
      for (int b = 0; b < bins; ++b)
        histo[b]
            = (last[(b + bins - 1) % bins] + last[b] + last[(b + 1) % bins])
              / 3.f;
    }

  float best = -1;
  for (int r = 0; r < int (harmony_rule::custom); ++r)
    for (int a = 0; a < 360; ++a)
      {
        colorharmonizer_settings trial{ .rule = harmony_rule (r),
                                        .anchor_hue = a / 360.f };
        const auto nodes = palette_nodes (trial);
        const float factor = _falloff (nodes.count, 1);
        float score = 0;
        for (int b = 0; b < bins; ++b)
          if (histo[b] > 0)
            {
              const float hue = (b + .5f) / bins;
              float distance = .5f;
              for (int n = 0; n < nodes.count; ++n)
                distance = std::min (distance, _distance (hue, nodes.hue[n]));
              score += histo[b] * std::exp (-distance * distance * factor);
            }
        if (score > best)
          {
            best = score;
            p.rule = trial.rule;
            p.anchor_hue = trial.anchor_hue;
          }
      }
}

float
harmony_picked_hue (const std::array<float, 3> &rgb,
                    dt_colorspaces_color_profile_type_t working)
{
  const auto m = columns (working_to_d65 (working));
  Halide::Runtime::Buffer<float> result (1);
  if (dt_hl_harmony_pick_cpu (rgb[0], rgb[1], rgb[2], m[0], m[1], m[2], m[3],
                              m[4], m[5], m[6], m[7], m[8],
                              result.raw_buffer ()))
    throw std::runtime_error ("cannot compute the picked hue");
  return result (0);
}

harmony_histogram
measure_harmony (device_chain &chain, const image_buffer &input,
                 dt_colorspaces_color_profile_type_t working)
{
  harmony_histogram result;
  auto histo = chain.array<float> ({ int (result.size ()) });
  const auto m = columns (working_to_d65 (working));
  chain.submit (kernels::harmony_histogram, input, m[0], m[1], m[2], m[3],
                m[4], m[5], m[6], m[7], m[8], white, histo);
  chain.read_host (histo);
  std::copy_n (histo->data (), result.size (), result.begin ());
  return result;
}

typed_settings
colorharmonizer_report (device_chain &chain, const image_buffer &input,
                        const colorharmonizer_settings &,
                        const operation_context &context)
{
  return typed_settings (measure_harmony (chain, input, context.working));
}

image_buffer
colorharmonizer (device_chain &chain, const image_buffer &input,
                 const colorharmonizer_settings &p,
                 const operation_context &context)
{
  const auto m = columns (working_to_d65 (context.working));
  if (context.reading)
    *context.reading = colorharmonizer_report (chain, input, p, context);
  const auto inv = columns (working_from_d65 (context.working));
  const auto &gamut
      = gamut_boundary (context.working, saturation_formula::ucs);
  const auto [h, count] = palette_nodes (p);
  const auto &s = p.node_saturation;
  const float falloff = _falloff (count, p.pull_width);
  const float cutoff = .03f * p.neutral_protection * p.neutral_protection
                       * p.neutral_protection;
  const auto out
      = chain.allocate (context.window, input.format (), input.grid ());
  if (p.smoothing > 0)
    {
      const double sigma = p.smoothing
                           * std::max (1.5, 8 * input.grid ().scale)
                           * std::max (1.f, p.pull_width);
      const auto k = gaussian_coefficients (sigma);
      chain.submit (kernels::colorharmonizer_smooth, input, gamut, m[0], m[1],
                    m[2], m[3], m[4], m[5], m[6], m[7], m[8], inv[0], inv[1],
                    inv[2], inv[3], inv[4], inv[5], inv[6], inv[7], inv[8],
                    h[0], h[1], h[2], h[3], s[0], s[1], s[2], s[3], count,
                    falloff, p.pull_strength, cutoff, white, k[0], k[1], k[2],
                    k[3], k[4], k[5], k[6], k[7], out);
    }
  else
    chain.submit (kernels::colorharmonizer, input, gamut, m[0], m[1], m[2],
                  m[3], m[4], m[5], m[6], m[7], m[8], inv[0], inv[1], inv[2],
                  inv[3], inv[4], inv[5], inv[6], inv[7], inv[8], h[0], h[1],
                  h[2], h[3], s[0], s[1], s[2], s[3], count, falloff,
                  p.pull_strength, cutoff, white, out);
  return out;
}
}
