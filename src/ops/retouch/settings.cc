/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/retouch/settings.h"
#include "runtime/bilateral.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <stdexcept>

namespace dt::ops
{
retouch_stroke::retouch_stroke (const operation_record &entry)
    : shape (entry.get<drawn_shape> ("shape")),
      algorithm (repair (entry.get<std::int32_t> ("algorithm"))),
      layer (entry.get<std::int32_t> ("layer")),
      opacity (entry.get ("opacity")),
      source{ entry.get ("source_x"), entry.get ("source_y") },
      angle (entry.get ("angle")),
      bilateral (entry.get<std::int32_t> ("blur") == 1),
      radius (entry.get ("radius"))
{
  color.fill (entry.get ("brightness"));
  if (entry.get<std::int32_t> ("fill") == 1)
    {
      color[0] += entry.get ("red");
      color[1] += entry.get ("green");
      color[2] += entry.get ("blue");
    }
}

retouch_settings::retouch_settings (const operation_values &values)
    : scales (values.get<std::int32_t> ("scales")),
      merge (values.get<std::int32_t> ("merge"))
{
  for (const auto &entry :
       values.get<std::vector<operation_record>> ("strokes"))
    strokes.emplace_back (entry);
}

retouch_view::retouch_view (const operation_fields &fields)
    : layer (std::get<std::int32_t> (fields.at ("layer"))),
      isolate (std::get<bool> (fields.at ("isolate"))),
      coverage (std::get<bool> (fields.at ("coverage"))),
      suppress (std::get<bool> (fields.at ("suppress"))),
      levels (std::get<std::vector<float>> (fields.at ("levels")))
{
  if (!levels.empty ()
      && !(levels.size () == 3 && levels[0] < levels[1]
           && levels[1] < levels[2]))
    throw std::invalid_argument ("invalid preview levels");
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
blur_area (const retouch_stroke &s, pixel_rect area, pixel_rect frame,
           double scale)
{
  const int reach = s.bilateral
                        ? bilateral_grid ({ frame.width, frame.height, scale },
                                          s.radius, 100)
                              .support ()
                              .radius
                        : int (std::ceil (4 * s.radius * scale));
  return grown (area, reach, frame);
}

int
detail_layers (int requested, pixel_rect frame, double scale)
{
  const double size = std::min (frame.width, frame.height) / scale;
  int n = requested;
  while (n > 0 && (1 << n) >= size)
    --n;
  return n;
}

// walk the repairs backwards from the output. what a repair reads before it
// writes adds to the samples that earlier repairs must supply
static pixel_rect
_region (const operation_values &values, pixel_rect frame, pixel_rect output,
         double scale)
{
  const retouch_settings p (values);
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
            needed.push_back (blur_area (*s, placed->area, frame, scale));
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
  if (const int details = detail_layers (p.scales, frame, scale))
    {
      int reach = 0;
      for (int layer = details; layer > 0; --layer)
        {
          trace (layer);
          reach += wavelet_step (layer, scale);
        }
      for (auto &r : needed)
        r = grown (r, reach, frame);
    }
  trace (0);
  for (const auto &r : needed)
    output = hull (output, r);
  return output;
}

static operation_support
_support (const operation_values &values, operation_grid grid)
{
  const retouch_settings p (values);
  const pixel_rect frame{ 0, 0, grid.width, grid.height };
  operation_support s;
  // working layer and output. details add the low pass, two sums and three
  // color conversions of a view
  int images = p.scales ? 8 : 2;
  if (!p.strokes.empty ())
    images += 5; // coverage, source, result and two iterations
  // a device holds a copy of each buffer
  s.managed_bytes_per_pixel = 2 * images * 4 * sizeof (float);
  for (const auto &stroke : p.strokes)
    {
      operation_support own;
      if (stroke.algorithm == repair::blur && stroke.bilateral)
        own = bilateral_grid (grid, stroke.radius, 100).support ();
      else if (stroke.algorithm == repair::blur)
        {
          own.bytes_per_pixel = 4 * 4 * sizeof (float);
          own.fixed_bytes = 2 * 2 * 4 * sizeof (float)
                            * std::size_t (std::max (grid.width, grid.height));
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
constexpr double brightest = 65504; // fill colors are unbounded working RGB

extern const operation_spec retouch_spec{
  .name = "retouch",
  .label = "retouch",
  .model = color_model::rgb,
  .fields
  = { { .key = "strokes",
        .label = "shapes",
        .initial = std::vector<operation_record>{},
        .record
        = { { .key = "shape",
              .label = "shape",
              .initial = drawn_shape (ellipse{ { .5f, .5f }, .02f, .02f }) },
            { .key = "algorithm",
              .label = "algorithm",
              .initial = 1,
              .max = 3,
              .step = 1,
              .choices = { "clone", "heal", "blur", "fill" } },
            { .key = "layer",
              .label = "scale",
              .initial = 0,
              .max = residual,
              .step = 1 },
            { .key = "opacity", .label = "mask opacity", .initial = 1.f },
            { .key = "source_x",
              .label = "horizontal source offset",
              .initial = 0.f,
              .min = -1 },
            { .key = "source_y",
              .label = "vertical source offset",
              .initial = 0.f,
              .min = -1 },
            { .key = "angle",
              .label = "source rotation",
              .initial = 0.f,
              .min = -pi,
              .max = pi },
            { .key = "blur",
              .label = "blur type",
              .initial = 0,
              .step = 1,
              .choices = { "gaussian", "bilateral" } },
            { .key = "radius",
              .label = "blur radius",
              .initial = 10.f,
              .min = .1f,
              .max = 200,
              .step = .1 },
            { .key = "fill",
              .label = "fill mode",
              .initial = 0,
              .step = 1,
              .choices = { "erase", "color" } },
            { .key = "red",
              .label = "red",
              .initial = 0.f,
              .min = -brightest,
              .max = brightest },
            { .key = "green",
              .label = "green",
              .initial = 0.f,
              .min = -brightest,
              .max = brightest },
            { .key = "blue",
              .label = "blue",
              .initial = 0.f,
              .min = -brightest,
              .max = brightest },
            { .key = "brightness",
              .label = "brightness",
              .initial = 0.f,
              .min = -1 } } },
      { .key = "scales",
        .label = "number of scales",
        .initial = 0,
        .max = residual - 1,
        .step = 1,
        .digits = 0 },
      { .key = "merge",
        .label = "merge from scale",
        .initial = 0,
        .max = residual - 1,
        .step = 1,
        .digits = 0 } },
  .support = _support,
  .region = _region,
  .view
  = { { .key = "layer",
        .label = "scale",
        .initial = 0,
        .max = residual,
        .step = 1 },
      { .key = "isolate", .label = "display wavelet scale", .initial = false },
      { .key = "coverage", .label = "display masks", .initial = false },
      { .key = "suppress", .label = "switch off shapes", .initial = false },
      { .key = "levels",
        .label = "preview levels",
        .initial = std::vector<float>{} } }
};
}
