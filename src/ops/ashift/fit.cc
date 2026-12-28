/*
    This file is part of darktable,
    Copyright (C) 2016-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "fit.h"
#include <algorithm>
#include <cmath>
#include <functional>
#include <numbers>

namespace dt::ops
{
namespace
{
using point = std::array<double, 4>;
struct vertex
{
  point p;
  double cost;
};

std::optional<point>
_minimize (point start, int count, int iterations, double scale,
           double tolerance, const std::function<double (point)> &objective)
{
  std::array<vertex, 5> space;
  auto simplex = std::span (space).first (count + 1);
  const auto evaluate = [&] (point p) { return vertex{ p, objective (p) }; };
  simplex[0] = evaluate (start);
  const double a = scale / std::numbers::sqrt2,
               b = a * (std::sqrt (count + 1) - 1) / count;
  for (int i = 0; i < count; ++i)
    {
      auto p = start;
      for (int j = 0; j < count; ++j)
        p[j] += b + (i == j ? a : 0);
      simplex[i + 1] = evaluate (p);
    }
  for (int step = 0; step < iterations; ++step)
    {
      std::ranges::sort (simplex, {}, &vertex::cost);
      const auto &first = simplex.front ();
      auto &worst = simplex.back ();
      point mean = start;
      std::fill_n (mean.begin (), count, 0.);
      for (int i = 0; i < count; ++i)
        for (int j = 0; j < count; ++j)
          mean[j] += simplex[i].p[j] / count;
      const auto trial = [&] (double factor)
        {
          auto p = mean;
          for (int j = 0; j < count; ++j)
            p[j] += factor * (mean[j] - worst.p[j]);
          return evaluate (p);
        };
      const auto mirror = trial (1);
      if (mirror.cost < first.cost)
        {
          const auto expand = trial (2);
          worst = expand.cost < mirror.cost ? expand : mirror;
        }
      else if (mirror.cost < simplex[count - 1].cost)
        worst = mirror;
      else if (const auto shrink = trial (mirror.cost < worst.cost ? .5 : -.5);
               shrink.cost < worst.cost)
        worst = shrink;
      else
        for (auto &v : simplex.subspan (1))
          {
            for (int j = 0; j < count; ++j)
              v.p[j] = (v.p[j] + first.p[j]) * .5;
            v.cost = objective (v.p);
          }
      double avg = 0, spread = 0;
      for (const auto &v : simplex)
        avg += v.cost / (count + 1);
      for (const auto &v : simplex)
        spread += (v.cost - avg) * (v.cost - avg);
      if (spread < count * tolerance * tolerance)
        return std::ranges::min (simplex, {}, &vertex::cost).p;
    }
  return {};
}
}

bool
ashift_guide::vertical (pixel_rect bounds) const
{
  return std::abs ((line.x2 - line.x1) * bounds.width)
         < std::abs ((line.y2 - line.y1) * bounds.height);
}

std::vector<ashift_guide>
ashift_guides (const ashift_settings &p, bool rectangle,
               const control_projection &path, int exif)
{
  std::vector<ashift_guide> result;
  for (const auto &line : rectangle ? p.quad : p.lines)
    result.push_back ({ line.in (control_space::input, path) });
  if (!rectangle)
    return result;
  if (result.empty ())
    {
      const auto bounds = path.input.bounds;
      const auto warp = solve_ashift (ashift_uncropped (p), bounds, 1, exif)
                            .value_or (std::nullopt);
      const control_projection turn{ next (bounds),
                                     warp ? warp->geometry ()
                                          : unchanged (next (bounds)) };
      for (float x : { .2f, .8f })
        {
          const auto a = turn.convert ({ x, .2f }, control_space::original,
                                       control_units::axes);
          const auto b = turn.convert ({ x, .8f }, control_space::original,
                                       control_units::axes);
          result.push_back (
              { { float (a.x), float (a.y), float (b.x), float (b.y) } });
        }
    }
  const auto left = result[0].line, right = result[1].line;
  result.push_back ({ { left.x1, left.y1, right.x1, right.y1 } });
  result.push_back ({ { left.x2, left.y2, right.x2, right.y2 } });
  return result;
}

float
ashift_straighten (pixel_point from, pixel_point to)
{
  const double dx = to.x - from.x, dy = to.y - from.y;
  if (std::hypot (dx, dy) < 25)
    return 0;
  return float (
      -std::remainder (std::atan2 (dy, dx) * 180 / std::numbers::pi, 90.));
}

std::optional<ashift_settings>
ashift_fit (ashift_settings p, const grid_map &axes,
            std::span<const ashift_guide> lines, ashift_axis axis,
            bool control, bool shift, bool portrait)
{
  const auto b = axes.area;
  const control_projection path{ tag<space::input> (b), axes };
  const auto endpoint = [&] (double x, double y)
    {
      const auto q = path.convert ({ x, y }, control_space::original,
                                   control_units::axes);
      return pixel_point{ q.x * b.width, q.y * b.height };
    };
  const bool both = axis == ashift_axis::both;
  const bool rotation = control || !shift, lens = !control || (both && shift);
  const bool flip = lens && portrait;
  const bool vertical = both || ((axis == ashift_axis::vertical) != flip);
  const bool horizontal = both || !vertical;
  struct segment
  {
    pixel_point a, b;
    double weight;
    bool vertical;
  };
  std::vector<segment> selected;
  std::array<int, 2> count{};
  std::array<double, 2> weights{};
  for (auto &line : lines)
    {
      const bool v = line.vertical (path.input.bounds) != axes.transpose;
      if (!line.selected || !(v ? vertical : horizontal))
        continue;
      const auto &[x, y, u, w, coordinates] = line.line;
      if (x == u && y == w)
        continue;
      selected.push_back (
          { endpoint (x, y), endpoint (u, w), line.weight, v });
      ++count[v];
      weights[v] += line.weight;
    }
  if ((vertical && count[1] < 2) || (horizontal && count[0] < 2))
    return {};
  using s = ashift_settings;
  struct variable
  {
    float s::*field;
    double limit;
  };
  std::vector<variable> variables;
  if (rotation)
    variables.push_back ({ &s::rotation, 180 });
  if (lens && vertical)
    variables.push_back ({ &s::lensshift_v, 2 });
  if (lens && horizontal)
    variables.push_back ({ &s::lensshift_h, 2 });
  if (both && !control && !shift)
    variables.push_back ({ &s::shear, .5 });
  point start{};
  const int n = int (variables.size ());
  for (int i = 0; i < n; ++i)
    {
      const auto [field, limit] = variables[i];
      start[i]
          = 2 * std::atanh (std::clamp (p.*field / limit, -.999998, .999998));
    }
  const auto score = [&] (point trial)
    {
      for (int i = 0; i < n; ++i)
        {
          const auto [field, limit] = variables[i];
          p.*field = float (limit * std::tanh (trial[i] * .5));
        }
      const auto m = ashift_matrix (p, b);
      std::array<double, 2> error{};
      for (const auto &l : selected)
        {
          const auto a = project_ashift (m, l.a), z = project_ashift (m, l.b);
          const double x = z.x - a.x, y = z.y - a.y;
          const double off = l.vertical ? x : y;
          const double ratio = off * off / (x * x + y * y);
          if (!std::isfinite (ratio))
            return 1e6;
          error[l.vertical] += l.weight * ratio * count[l.vertical]
                               / (weights[l.vertical] * selected.size ());
        }
      return 1e6 * std::sqrt (error[0] + error[1] - error[0] * error[1]);
    };
  const auto best = _minimize (start, n, 400, 1, .001, score);
  if (!best)
    return {};
  score (*best);
  const auto solution = solve_ashift (ashift_uncropped (p), b);
  if (!solution)
    return {};
  const auto &warp = *solution;
  if (warp
      && (warp->output.width - 1.) * (warp->output.height - 1.)
             > 4. * b.width * b.height)
    return {};
  return ashift_autocrop (std::move (p), b);
}

ashift_settings
ashift_autocrop (ashift_settings p, pixel_rect b,
                 std::optional<pixel_point> center)
{
  auto result = ashift_uncropped (p);
  if (p.cropmode == ashift_crop::off)
    return result;
  const auto solution = solve_ashift (result, b);
  if (!solution)
    return p;
  const auto &warp = *solution;
  if (!warp)
    return result;
  const double w = b.width, h = b.height;
  const auto at = [&] (double x, double y)
    { return project_ashift (warp->forward, { b.x + x * w, b.y + y * h }); };
  const std::array corner{ at (0, 0), at (0, 1), at (1, 1), at (1, 0) };
  const auto [l, r] = std::ranges::minmax (corner, {}, &pixel_point::x);
  const auto [t, d] = std::ranges::minmax (corner, {}, &pixel_point::y);
  const double width = r.x - l.x, height = d.y - t.y;
  const double angle = std::atan2 (h, w);
  const auto measure = [&] (point trial)
    {
      const auto c = center
                         ? pixel_point{ center->x * width, center->y * height }
                         : at (trial[0], trial[1]);
      const double x = std::cos (trial[2]), y = std::sin (trial[2]);
      double radius = INFINITY;
      // every edge a*x+b*y+c=0 bounds the half diagonal by the
      // distance to that edge divided by |a cos(theta)| + |b sin(theta)|
      for (int i = 0; i < 4; ++i)
        {
          const auto from = corner[i], to = corner[(i + 1) % 4];
          const double a = to.y - from.y, bx = from.x - to.x;
          radius = std::min (radius,
                             (a * (c.x - from.x) + bx * (c.y - from.y))
                                 / (std::abs (a * x) + std::abs (bx * y)));
        }
      if (radius <= 0 || x <= 0 || y <= 0)
        return 0.;
      result.cl = float (std::clamp ((c.x - radius * x) / width, 0., 1.));
      result.cr = float (std::clamp ((c.x + radius * x) / width, 0., 1.));
      result.ct = float (std::clamp ((c.y - radius * y) / height, 0., 1.));
      result.cb = float (std::clamp ((c.y + radius * y) / height, 0., 1.));
      return -4 * radius * radius * x * y;
    };
  const point start{ .5, .5, angle };
  if (center)
    {
      if (-measure (start) < .01 * w * h)
        return p;
    }
  else
    {
      const auto fit
          = _minimize (start, p.cropmode == ashift_crop::largest ? 3 : 2, 100,
                       .5, 100, measure);
      if (!fit || measure (*fit) >= 0)
        return ashift_uncropped (p);
    }
  if (result.cl >= result.cr || result.ct >= result.cb)
    return p;
  return result;
}
}
