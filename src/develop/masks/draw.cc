/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "develop/masks/draw.h"
#include "kernels/mask_ellipse.h"
#include "kernels/mask_gradient.h"
#include "kernels/mask_stroke.h"

#include <algorithm>
#include <cmath>

namespace dt
{
namespace
{
mask_point _pixel(mask_point p, pixel_rect frame)
{
  return {frame.x + p.x * frame.width - .5f, frame.y + p.y * frame.height - .5f};
}

mask_point _lerp(mask_point a, mask_point b, float t)
{
  return {std::lerp(a.x, b.x, t), std::lerp(a.y, b.y, t)};
}

struct segment
{
  const mask_knot &a, &b;
  mask_point p, q, r, s;
  segment(const mask_knot &a, const mask_knot &b, pixel_rect frame)
      : a(a), b(b), p(_pixel(a.point, frame)), q(_pixel(a.out.value_or(a.point), frame)),
        r(_pixel(b.in.value_or(b.point), frame)), s(_pixel(b.point, frame)) {}

  int steps() const
  {
    if(!a.out && !b.in) return 1;
    // the chord error is bounded by max |B''| / (8 n^2). bound the
    // second derivative by the two endpoint values for a cubic
    const auto curvature = [](mask_point u, mask_point v, mask_point w) {
      return std::hypot(u.x - 2 * v.x + w.x, u.y - 2 * v.y + w.y);
    };
    const float n = std::ceil(std::sqrt(3.f * std::max(curvature(p, q, r), curvature(q, r, s))));
    if(!(n <= 65536)) throw std::length_error("mask curve too large");
    return std::max(1, int(n));
  }

  mask_point position(float t) const
  {
    const auto u = _lerp(p, q, t), v = _lerp(q, r, t), w = _lerp(r, s, t);
    return _lerp(_lerp(u, v, t), _lerp(v, w, t), t);
  }
};

void _segments(const stroke &path, pixel_rect domain, const auto &visit)
{
  const auto &nodes = path.knots;
  for(std::size_t i = 1; i < nodes.size(); ++i) visit(segment(nodes[i - 1], nodes[i], domain));
  if(path.closed || nodes.size() == 1) visit(segment(nodes.back(), nodes.front(), domain));
}
}

std::size_t stroke_vertices(const stroke &s, pixel_rect domain)
{
  std::size_t total = 1;
  _segments(s, domain, [&](const segment &part) { total += part.steps(); });
  if(total > INT_MAX / (5 * sizeof(float))) throw std::length_error("mask stroke too large");
  return total;
}

image_buffer draw_shape(const mask &shape, pixel_rect domain, const image_buffer &input, device_chain *chain)
{
  const float side = std::min(domain.width, domain.height);
  const auto draw = [&](const auto &kernel, const auto &...args) {
    return invoke_image(chain, input.bounds(), {color_model::none, channel_role::coverage}, input.grid(),
                        kernel, args...);
  };
  if(const auto *e = std::get_if<ellipse>(&shape.value))
  {
    const auto p = _pixel(e->center, domain);
    const float a = side * e->rx, b = side * e->ry;
    const float outer_a = a + e->border * (e->proportional ? a : side);
    const float outer_b = b + e->border * (e->proportional ? b : side);
    return draw(kernels::mask_ellipse, p.x, p.y, a, b, outer_a, outer_b,
                std::cos(e->angle), std::sin(e->angle));
  }
  if(const auto *g = std::get_if<gradient>(&shape.value))
  {
    const auto p = _pixel(g->center, domain);
    return draw(kernels::mask_gradient, p.x, p.y, std::cos(g->angle), std::sin(g->angle),
                g->width * side, g->curvature / side, int(g->sigmoid));
  }
  const auto &s = std::get<stroke>(shape.value);
  auto points = std::make_shared<Halide::Runtime::Buffer<float>>(5, int(stroke_vertices(s, domain)));
  int n = 0;
  _segments(s, domain, [&](const segment &part) {
    const int steps = part.steps();
    for(int j = n ? 1 : 0; j <= steps; ++j)
    {
      const float t = float(j) / steps;
      const auto p = part.position(t);
      (*points)(0, n) = p.x;
      (*points)(1, n) = p.y;
      (*points)(2, n) = side * std::lerp(part.a.radius, part.b.radius, t);
      (*points)(3, n) = std::lerp(part.a.hardness, part.b.hardness, t);
      (*points)(4, n) = std::lerp(part.a.density, part.b.density, t);
      ++n;
    }
  });
  return draw(kernels::mask_stroke, points, int(s.closed));
}
}
