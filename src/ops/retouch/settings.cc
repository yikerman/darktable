/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/retouch/settings.h"
#include "ir/operation_definition.hpp"
#include "runtime/bilateral.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <stdexcept>

namespace dt::ops
{
std::array<float, 3>
retouch_stroke::fill () const
{
  auto result = colored ? color : std::array<float, 3>{};
  for (auto &c : result)
    c += brightness;
  return result;
}

static bool
_valid_view (const retouch_view &v)
{
  return v.levels.empty ()
         || (v.levels.size () == 3 && v.levels[0] < v.levels[1]
             && v.levels[1] < v.levels[2]);
}

static pixel_rect
_shifted (pixel_rect r, int dx, int dy)
{
  return { r.x + dx, r.y + dy, r.width, r.height };
}

pixel_rect
placed_repair::source (pixel_rect part, pixel_rect frame) const
{
  if (angle == 0)
    return _shifted (part, dx, dy);
  const double c = std::cos (angle), s = std::sin (angle);
  double left = INFINITY, top = INFINITY, right = -INFINITY,
         bottom = -INFINITY;
  for (const int px : { part.x, part.x + part.width - 1 })
    for (const int py : { part.y, part.y + part.height - 1 })
      {
        const double sx = x + dx + (px - x) * c - (py - y) * s,
                     sy = y + dy + (px - x) * s + (py - y) * c;
        left = std::min (left, sx);
        top = std::min (top, sy);
        right = std::max (right, sx);
        bottom = std::max (bottom, sy);
      }
  // both taps of the interpolation and one more for rounding. the image
  // continues with its border, where both taps must exist as well
  const auto clip = [] (double low, double high, int first, int count)
    {
      const int last = first + count - 1;
      const int a = int (std::clamp<double> (std::floor (low) - 1, first,
                                             std::max (first, last - 1)));
      const int b = int (std::clamp<double> (
          std::ceil (high) + 1, std::min (first + 1, last), last));
      return std::pair (a, b - a + 1);
    };
  const auto [l, w] = clip (left, right, frame.x, frame.width);
  const auto [t, h] = clip (top, bottom, frame.y, frame.height);
  return { l, t, w, h };
}

std::optional<placed_repair>
place (const retouch_stroke &s, pixel_rect frame)
{
  auto area = shape_area (s.shape, frame);
  if (!area)
    return {};
  placed_repair p{ *area, 0, 0, 0, 0, 0 };
  if (s.algorithm != repair::clone && s.algorithm != repair::heal)
    return p;

  p.dx = int (std::lround (s.source.x * frame.width));
  p.dy = int (std::lround (s.source.y * frame.height));
  p.angle = s.angle;
  const auto center = shape_center (s.shape, frame);
  p.x = frame.x + center.x * frame.width - .5;
  p.y = frame.y + center.y * frame.height - .5;
  // healing needs unchanged samples around the shape
  if (s.algorithm == repair::heal)
    p.area = grown (p.area, 1, frame);
  // a sample without a source keeps its value
  area = intersection (p.area, _shifted (frame, -p.dx, -p.dy));
  if (!area)
    return {};
  p.area = *area;
  return p;
}

pixel_rect
blur_area (const retouch_stroke &s, pixel_rect area,
           const operation_frame &frame)
{
  const int reach = s.bilateral
                        ? bilateral_grid (frame, s.radius, 100).reach ()
                        : int (std::ceil (4 * s.radius * frame.scale));
  return grown (area, reach, frame.bounds);
}

int
detail_layers (int requested, const operation_frame &frame)
{
  const double size
      = std::min (frame.bounds.width, frame.bounds.height) / frame.scale;
  int n = requested;
  while (n > 0 && (1 << n) >= size)
    --n;
  return n;
}

// walk the repairs backwards from the output. what a repair reads before it
// writes adds to the samples that earlier repairs must supply
static input_area
_needs (const retouch_settings &p, const operation_frame &input,
        output_area window)
{
  const pixel_rect frame = input.bounds;
  pixel_rect output = window;
  std::vector<pixel_rect> needed{ output };
  const auto trace = [&] (int layer)
    {
      for (auto s = p.strokes.rbegin (); s != p.strokes.rend (); ++s)
        {
          if (s->layer != layer || s->algorithm == repair::fill)
            continue;
          const auto placed = place (*s, frame);
          if (!placed)
            continue;
          std::optional<pixel_rect> hit;
          for (const auto &r : needed)
            if (const auto part = intersection (r, placed->area))
              hit = hit ? hull (*hit, *part) : *part;
          if (!hit)
            continue;
          if (s->algorithm == repair::blur)
            needed.push_back (blur_area (*s, placed->area, input));
          else
            {
              // each healed sample depends on the whole outline
              if (s->algorithm == repair::heal)
                needed.push_back (*(hit = placed->area));
              needed.push_back (placed->source (*hit, frame));
            }
        }
    };

  trace (residual);
  if (const int details = detail_layers (p.scales, input))
    {
      int reach = 0;
      for (int layer = details; layer > 0; --layer)
        {
          trace (layer);
          reach += wavelet_step (layer, input.scale);
        }
      for (auto &r : needed)
        r = grown (r, reach, frame);
    }
  trace (0);
  for (const auto &r : needed)
    output = hull (output, r);
  return tag<space::input> (output);
}

static operation_memory
_memory (const retouch_settings &p, const operation_frame &input)
{
  const auto frame = input.bounds;
  operation_memory s;
  // working layer and output. details add the low pass, two sums and three
  // color conversions of a view
  int images = p.scales ? 8 : 2;
  if (!p.strokes.empty ())
    images += 5; // coverage, source, result and two iterations
  // a device holds a copy of each buffer
  s.managed_bytes_per_pixel = 2 * images * 4 * sizeof (float);
  for (const auto &stroke : p.strokes)
    {
      operation_memory own;
      if (stroke.algorithm == repair::blur && stroke.bilateral)
        own = bilateral_grid (input, stroke.radius, 100).memory ();
      else if (stroke.algorithm == repair::blur)
        {
          own.bytes_per_pixel = 4 * 4 * sizeof (float);
          own.fixed_bytes
              = 2 * 2 * 4 * sizeof (float)
                * std::size_t (std::max (frame.width, frame.height));
        }
      s.bytes_per_pixel = std::max (s.bytes_per_pixel, own.bytes_per_pixel);
      s.fixed_bytes = std::max (s.fixed_bytes, own.fixed_bytes);
    }
  for (const auto &stroke : p.strokes)
    if (const auto *line = std::get_if<dt::stroke> (&stroke.shape))
      s.fixed_bytes
          += 2 * sizeof (stroke_vertex) * stroke_vertices (*line, frame);
  return s;
}

constexpr float pi = std::numbers::pi_v<float>;
// a switch that is saved as one of two choices
static member_of<retouch_stroke>
_choice (bool retouch_stroke::*value)
{
  return { value, [] (bool v) { return std::int32_t (v); },
           [] (std::int32_t saved, bool &v)
             {
               v = saved == 1;
               return true;
             } };
}

constexpr double brightest = 65504; // fill colors are unbounded working RGB

static std::vector<field<retouch_stroke>>
_stroke_fields ()
{
  using s = retouch_stroke;
  return { { .key = "shape", .value = &s::shape, .label = "shape" },
           { .key = "algorithm",
             .value = &s::algorithm,
             .label = "algorithm",
             .choices = { "clone", "heal", "blur", "fill" } },
           { .key = "layer",
             .value = &s::layer,
             .label = "scale",
             .max = residual,
             .step = 1 },
           { .key = "opacity", .value = &s::opacity, .label = "mask opacity" },
           { .key = "source_x",
             .value = [] (auto &p) -> auto & { return p.source.x; },
             .label = "horizontal source offset",
             .min = -1 },
           { .key = "source_y",
             .value = [] (auto &p) -> auto & { return p.source.y; },
             .label = "vertical source offset",
             .min = -1 },
           { .key = "angle",
             .value = &s::angle,
             .label = "source rotation",
             .min = -pi,
             .max = pi },
           { .key = "blur",
             .value = _choice (&s::bilateral),
             .label = "blur type",
             .choices = { "gaussian", "bilateral" } },
           { .key = "radius",
             .value = &s::radius,
             .label = "blur radius",
             .min = .1f,
             .max = 200,
             .step = .1 },
           { .key = "fill",
             .value = _choice (&s::colored),
             .label = "fill mode",
             .choices = { "erase", "color" } },
           { .key = "red",
             .value = [] (auto &p) -> auto & { return p.color[0]; },
             .label = "red",
             .min = -brightest,
             .max = brightest },
           { .key = "green",
             .value = [] (auto &p) -> auto & { return p.color[1]; },
             .label = "green",
             .min = -brightest,
             .max = brightest },
           { .key = "blue",
             .value = [] (auto &p) -> auto & { return p.color[2]; },
             .label = "blue",
             .min = -brightest,
             .max = brightest },
           { .key = "brightness",
             .value = &s::brightness,
             .label = "brightness",
             .min = -1 } };
}

using s = retouch_settings;
using v = retouch_view;
extern const operation_spec retouch_spec = operation_definition<s>{
  .label = "retouch",
  .model = color_model::rgb,
  .fields = { { .key = "strokes",
                .value = { &s::strokes, _stroke_fields () },
                .label = "shapes" },
              { .key = "scales",
                .value = &s::scales,
                .label = "number of scales",
                .max = residual - 1,
                .step = 1,
                .digits = 0 },
              { .key = "merge",
                .value = &s::merge,
                .label = "merge from scale",
                .max = residual - 1,
                .step = 1,
                .digits = 0 } },
  .needs = _needs,
  .memory = _memory,
  .order = 20,
  .view = parameters<v> (
      { { .key = "layer",
          .value = &v::layer,
          .label = "scale",
          .max = residual,
          .step = 1 },
        { .key = "isolate",
          .value = &v::isolate,
          .label = "display wavelet scale" },
        { .key = "coverage", .value = &v::coverage, .label = "display masks" },
        { .key = "suppress",
          .value = &v::suppress,
          .label = "switch off shapes" },
        { .key = "levels", .value = &v::levels, .label = "preview levels" } },
      _valid_view)
};
}
