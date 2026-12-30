/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/masks/shape.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace dt
{
namespace
{
mask_point
_pixel (mask_point p, pixel_rect frame)
{
  return { frame.x + p.x * frame.width - .5f,
           frame.y + p.y * frame.height - .5f };
}

mask_point
_lerp (mask_point a, mask_point b, float t)
{
  return { std::lerp (a.x, b.x, t), std::lerp (a.y, b.y, t) };
}

struct segment
{
  const mask_knot &a, &b;
  mask_point p, q, r, s;
  segment (const mask_knot &a, const mask_knot &b, pixel_rect frame)
      : a (a), b (b), p (_pixel (a.point, frame)),
        q (_pixel (a.out.value_or (a.point), frame)),
        r (_pixel (b.in.value_or (b.point), frame)),
        s (_pixel (b.point, frame))
  {
  }

  int
  steps () const
  {
    if (!a.out && !b.in)
      return 1;
    // the chord error is bounded by max |B''| / (8 n^2). bound the
    // second derivative by the two endpoint values for a cubic
    const auto curvature = [] (mask_point u, mask_point v, mask_point w)
      { return std::hypot (u.x - 2 * v.x + w.x, u.y - 2 * v.y + w.y); };
    const float n = std::ceil (
        std::sqrt (3.f * std::max (curvature (p, q, r), curvature (q, r, s))));
    if (!(n <= 65536))
      throw std::length_error ("mask curve too large");
    return std::max (1, int (n));
  }

  mask_point
  position (float t) const
  {
    const auto u = _lerp (p, q, t), v = _lerp (q, r, t), w = _lerp (r, s, t);
    return _lerp (_lerp (u, v, t), _lerp (v, w, t), t);
  }
};

void
_segments (const stroke &path, pixel_rect domain, const auto &visit)
{
  const auto &nodes = path.knots;
  for (std::size_t i = 1; i < nodes.size (); ++i)
    visit (segment (nodes[i - 1], nodes[i], domain));
  if (path.closed || nodes.size () == 1)
    visit (segment (nodes.back (), nodes.front (), domain));
}

// the falloff of an ellipse ends here, in samples
std::pair<float, float>
_outer (const ellipse &e, float side)
{
  const float a = side * e.rx, b = side * e.ry;
  return { a + e.border * (e.proportional ? a : side),
           b + e.border * (e.proportional ? b : side) };
}

float
_side (pixel_rect domain)
{
  return std::min (domain.width, domain.height);
}
}

channel_scale
mask_scale (mask_channel c, float boost)
{
  const bool signed_lab = c == mask_channel::lab_a || c == mask_channel::lab_b;
  const bool jz = c == mask_channel::jz || c == mask_channel::cz;
  const float span = std::exp2 (boost) * (jz ? .01f : 1.f);
  return { signed_lab ? -.5f * span : 0.f, span };
}

bool
parametric::adjustable () const
{
  return component <= mask_channel::blue || component == mask_channel::jz
         || component == mask_channel::cz
         || (component >= mask_channel::lab_l
             && component < mask_channel::lab_hue);
}

bool
parametric::show_output () const
{
  return view == range_view::both
         || (view == range_view::automatic
             && (bands[1].enabled || bands[1].limits != mask_band{}.limits));
}

void
parametric::set_boost (float ev)
{
  const auto scale = mask_scale (component, ev);
  const auto low = scale.start, high = low + scale.span;
  for (auto &band : bands)
    {
      if (!band.enabled && band.limits == mask_band{}.limits)
        continue;
      auto &v = band.limits;
      for (auto &end : v)
        if (std::abs (end) != std::numeric_limits<float>::max ())
          end = std::clamp (end, low, high);
      if (v[1] <= low && v[2] >= high)
        band.enabled = false;
    }
  boost = ev;
}

bool
valid_shape (const drawn_shape &shape)
{
  const auto unit = [] (float x) { return x >= 0 && x <= 1; };
  const auto finite = [] (float x) { return std::isfinite (x); };
  const auto point
      = [&] (mask_point p) { return finite (p.x) && finite (p.y); };
  if (auto *e = std::get_if<ellipse> (&shape))
    return point (e->center) && e->rx > 0 && e->ry > 0 && e->border >= 0
           && finite (e->rx) && finite (e->ry) && finite (e->angle)
           && finite (e->border);
  if (auto *g = std::get_if<gradient> (&shape))
    return point (g->center) && finite (g->angle) && g->width > 0
           && finite (g->width) && std::abs (g->curvature) <= 2;
  const auto &s = std::get<stroke> (shape);
  return !(s.closed && s.linear_falloff)
         && s.knots.size () >= (s.closed ? 3u : 1u) && s.knots.size () <= 65536
         && std::ranges::all_of (
             s.knots,
             [&] (const mask_knot &k)
               {
                 return point (k.point)
                        && (s.closed ? k.radius >= 0 : k.radius > 0)
                        && finite (k.radius) && unit (k.hardness)
                        && unit (k.density) && (!k.in || point (*k.in))
                        && (!k.out || point (*k.out));
               });
}

std::size_t
stroke_vertices (const stroke &s, pixel_rect domain)
{
  std::size_t total = 1;
  _segments (s, domain, [&] (const segment &part) { total += part.steps (); });
  if (total > INT_MAX / sizeof (stroke_vertex))
    throw std::length_error ("mask stroke too large");
  return total;
}

std::vector<stroke_vertex>
stroke_outline (const stroke &s, pixel_rect domain)
{
  const float side = _side (domain);
  std::vector<stroke_vertex> points;
  points.reserve (stroke_vertices (s, domain));
  _segments (s, domain,
             [&] (const segment &part)
               {
                 const int steps = part.steps ();
                 for (int j = points.empty () ? 0 : 1; j <= steps; ++j)
                   {
                     const float t = float (j) / steps;
                     const auto p = part.position (t);
                     points.push_back (
                         { p.x, p.y,
                           side * std::lerp (part.a.radius, part.b.radius, t),
                           std::lerp (part.a.hardness, part.b.hardness, t),
                           std::lerp (part.a.density, part.b.density, t) });
                   }
               });
  return points;
}

std::optional<pixel_rect>
shape_area (const drawn_shape &shape, pixel_rect domain)
{
  if (std::holds_alternative<gradient> (shape))
    return domain;
  double left = INFINITY, top = INFINITY, right = -INFINITY,
         bottom = -INFINITY;
  const auto include = [&] (mask_point p, double rx, double ry)
    {
      left = std::min (left, p.x - rx);
      top = std::min (top, p.y - ry);
      right = std::max (right, p.x + rx);
      bottom = std::max (bottom, p.y + ry);
    };
  if (const auto *e = std::get_if<ellipse> (&shape))
    {
      const auto [a, b] = _outer (*e, _side (domain));
      const double c = std::cos (e->angle), s = std::sin (e->angle);
      include (_pixel (e->center, domain), std::hypot (a * c, b * s),
               std::hypot (a * s, b * c));
    }
  else
    for (const auto &v : stroke_outline (std::get<stroke> (shape), domain))
      include ({ v.x, v.y }, v.radius, v.radius);
  const int x = std::floor (
      std::clamp<double> (left, domain.x, domain.x + domain.width));
  const int y = std::floor (
      std::clamp<double> (top, domain.y, domain.y + domain.height));
  const int r = std::ceil (std::clamp<double> (right, domain.x - 1,
                                               domain.x + domain.width - 1))
                + 1;
  const int d = std::ceil (std::clamp<double> (bottom, domain.y - 1,
                                               domain.y + domain.height - 1))
                + 1;
  if (r <= x || d <= y)
    return {};
  return pixel_rect{ x, y, r - x, d - y };
}

mask_point
shape_center (const drawn_shape &shape, pixel_rect domain)
{
  if (const auto *e = std::get_if<ellipse> (&shape))
    return e->center;
  if (const auto *g = std::get_if<gradient> (&shape))
    return g->center;
  const auto &s = std::get<stroke> (shape);
  const auto points = stroke_outline (s, domain);
  // center of the enclosed area, or of the line's length. work relative to
  // the first vertex, where products of large coordinates would cancel
  const double ox = points.front ().x, oy = points.front ().y;
  double sum = 0, x = 0, y = 0;
  const auto gather = [&] (bool area)
    {
      sum = x = y = 0;
      for (std::size_t i = 1; i < points.size (); ++i)
        {
          // a triangle with the first vertex, or the segment itself
          const double ax = points[i - 1].x - ox, ay = points[i - 1].y - oy;
          const double bx = points[i].x - ox, by = points[i].y - oy;
          const double weight
              = area ? ax * by - bx * ay : std::hypot (bx - ax, by - ay);
          const double corners = area ? 3 : 2;
          sum += weight;
          x += weight * (ax + bx) / corners;
          y += weight * (ay + by) / corners;
        }
    };
  gather (s.closed);
  if (s.closed && std::abs (sum) < 1e-6)
    gather (false);
  if (sum != 0)
    {
      x /= sum;
      y /= sum;
    }
  return { float ((ox + x + .5 - domain.x) / domain.width),
           float ((oy + y + .5 - domain.y) / domain.height) };
}

bool
shape_covers (const drawn_shape &shape, pixel_rect domain, mask_point at)
{
  const auto p = _pixel (at, domain);
  if (const auto *e = std::get_if<ellipse> (&shape))
    {
      const auto [a, b] = _outer (*e, _side (domain));
      const auto c = _pixel (e->center, domain);
      const float s = std::sin (e->angle), k = std::cos (e->angle);
      return std::hypot (((p.x - c.x) * k + (p.y - c.y) * s) / a,
                         ((p.y - c.y) * k - (p.x - c.x) * s) / b)
             <= 1;
    }
  const auto *s = std::get_if<stroke> (&shape);
  if (!s)
    return true;
  bool inside = false;
  const auto points = stroke_outline (*s, domain);
  for (std::size_t i = 1; i < points.size (); ++i)
    {
      const auto &a = points[i - 1], &b = points[i];
      const float dx = b.x - a.x, dy = b.y - a.y, length = dx * dx + dy * dy;
      const float t
          = length > 0
                ? std::clamp (((p.x - a.x) * dx + (p.y - a.y) * dy) / length,
                              0.f, 1.f)
                : 0;
      if (std::hypot (p.x - a.x - t * dx, p.y - a.y - t * dy)
          <= std::lerp (a.radius, b.radius, t))
        return true;
      if ((a.y > p.y) != (b.y > p.y)
          && ((p.x - a.x) * dy < (p.y - a.y) * dx) == (dy > 0))
        inside = !inside;
    }
  return s->closed && inside;
}

static void
_each_point (drawn_shape &shape, const auto &visit)
{
  if (auto *e = std::get_if<ellipse> (&shape))
    visit (e->center);
  else if (auto *g = std::get_if<gradient> (&shape))
    visit (g->center);
  else
    for (auto &k : std::get<stroke> (shape).knots)
      {
        visit (k.point);
        if (k.in)
          visit (*k.in);
        if (k.out)
          visit (*k.out);
      }
}

void
move_shape (drawn_shape &shape, float dx, float dy)
{
  _each_point (shape, [=] (mask_point &p) { p = { p.x + dx, p.y + dy }; });
}

void
scale_shape (drawn_shape &shape, pixel_rect domain, float factor)
{
  const auto c = shape_center (shape, domain);
  _each_point (shape,
               [=] (mask_point &p)
                 {
                   p = { std::lerp (c.x, p.x, factor),
                         std::lerp (c.y, p.y, factor) };
                 });
  if (auto *e = std::get_if<ellipse> (&shape))
    {
      e->rx *= factor;
      e->ry *= factor;
      if (!e->proportional)
        e->border *= factor;
    }
  else if (auto *g = std::get_if<gradient> (&shape))
    g->width *= factor;
  else
    for (auto &k : std::get<stroke> (shape).knots)
      k.radius *= factor;
}
}
