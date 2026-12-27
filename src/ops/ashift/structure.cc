/*
    This file is part of darktable,
    Copyright (C) 2016-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "core/work_queue.h"
#include "dt_hl_ashift_features_cpu.h"
#include "fit.h"
#include "kernels/ashift_gamma.h"
#include "kernels/bilateral_grid.h"
#include "runtime/bilateral.h"
#include "runtime/device.h"
#include "runtime/point.h"
#include <algorithm>
#include <cmath>
#include <numbers>
#include <random>
#include <ranges>

namespace dt::ops
{
namespace
{
constexpr double precision = std::numbers::pi / 8;
struct feature
{
  int x, y;
  float strength, angle;
  bool used = false;
};

image_buffer
_enhance (const image_buffer &image, bool raw, bool detail)
{
  const auto b = image.bounds ();
  return on_host (
      [&] (device_chain &chain)
        {
          auto rgb = image;
          if (raw)
            rgb = invoke_image (chain, b, image.format (), image.grid (),
                                kernels::ashift_gamma, image);
          if (!detail)
            return rgb;
          const auto lab = rgb_to_lab (chain, rgb, DT_COLORSPACE_LIN_REC709);
          const bilateral_grid g ({ tag<space::input> (b) },
                                  std::min (b.width, b.height) * .02f, 5);
          const auto enhanced = invoke_image (
              chain, b, lab.format (), lab.grid (), kernels::bilateral_grid,
              lab, g.extent (0, b.width), g.extent (0, b.height), g.depth,
              g.sigma, g.spatial, g.range, g.gain (10), 0, 0, 1);
          return lab_to_rgb (chain, enhanced, DT_COLORSPACE_LIN_REC709);
        });
}

struct rectangle
{
  double x, y, dx, dy, lo, hi, width, probability = .125;
  double
  length () const
  {
    return hi - lo;
  }
};

rectangle
_fit (std::span<feature *const> group, double direction)
{
  double x = 0, y = 0, total = 0;
  for (const auto *p : group)
    {
      x += p->strength * p->x;
      y += p->strength * p->y;
      total += p->strength;
    }
  x /= total;
  y /= total;
  double a = 0, b = 0;
  for (const auto *p : group)
    {
      const double u = p->x - x, v = p->y - y;
      a += p->strength * (u * u - v * v);
      b += p->strength * 2 * u * v;
    }
  double theta = .5 * std::atan2 (b, a);
  if (std::cos (direction - theta) < 0)
    theta += std::numbers::pi;
  const double dx = std::cos (theta), dy = std::sin (theta);
  double lo = 0, hi = 0, left = 0, right = 0;
  for (const auto *p : group)
    {
      const double u = (p->x - x) * dx + (p->y - y) * dy,
                   v = (p->y - y) * dx - (p->x - x) * dy;
      lo = std::min (lo, u);
      hi = std::max (hi, u);
      left = std::min (left, v);
      right = std::max (right, v);
    }
  return { x, y, dx, dy, lo, hi, std::max (1., right - left) };
}

// negative log probability of seeing at least k aligned tangents under
// the uniform null model, corrected for the number of candidate rectangles
double
_significance (const rectangle &r, std::span<const feature> features,
               int width, int height, double log_tests)
{
  const auto y1 = r.y + r.lo * r.dy, y2 = r.y + r.hi * r.dy;
  const double span = std::abs (r.dx) * r.width * .5;
  const int top = std::max (0, int (std::ceil (std::min (y1, y2) - span)));
  const int end
      = std::min (height, int (std::floor (std::max (y1, y2) + span)) + 1);
  int n = 0, k = 0;
  const double angle = std::atan2 (r.dy, r.dx),
               limit = std::cos (r.probability * std::numbers::pi);
  for (int y = top; y < end; ++y)
    {
      double left = -r.x, right = width - 1 - r.x;
      const auto slice = [&] (double a, double b, double low, double high)
        {
          if (a == 0)
            {
              if (b < low || b > high)
                right = left - 1;
              return;
            }
          const double u = (low - b) / a, v = (high - b) / a;
          left = std::max (left, std::min (u, v));
          right = std::min (right, std::max (u, v));
        };
      slice (r.dx, (y - r.y) * r.dy, r.lo, r.hi);
      slice (-r.dy, (y - r.y) * r.dx, -.5 * r.width, .5 * r.width);
      if (left > right)
        continue;
      const int begin = int (std::ceil (left + r.x)),
                last = int (std::floor (right + r.x));
      n += last - begin + 1;
      auto it = std::ranges::lower_bound (features, std::pair{ y, begin }, {},
                                          [] (const feature &f)
                                            { return std::pair{ f.y, f.x }; });
      for (; it != features.end () && it->y == y && it->x <= last; ++it)
        k += std::cos (it->angle - angle) >= limit;
    }
  const double p = r.probability;
  if (k <= n * p)
    return -log_tests;
  const double first = std::lgamma (n + 1.) - std::lgamma (k + 1.)
                       - std::lgamma (n - k + 1.) + k * std::log (p)
                       + (n - k) * std::log1p (-p);
  double sum = 1, term = 1;
  for (int i = k + 1; i <= n && term > 1e-9; ++i)
    {
      term *= (n - i + 1) * p / (i * (1 - p));
      sum += term;
    }
  return -(first + std::log (sum)) / std::numbers::ln10 - log_tests;
}

bool
_improve (rectangle &r, std::span<const feature> features, int width,
          int height, double log_tests)
{
  const auto score = [&] (const rectangle &line)
    { return _significance (line, features, width, height, log_tests); };
  double best = score (r);
  if (best > 0)
    return true;
  for (int pass : { -2, 0, 1, -1, -2 })
    {
      auto trial = r;
      for (int i = 0; i < 5; ++i)
        {
          if (pass == -2)
            trial.probability *= .5;
          else
            {
              if (trial.width < 1)
                break;
              trial.width -= .5;
              trial.x -= pass * trial.dy * .25;
              trial.y += pass * trial.dx * .25;
            }
          if (double value = score (trial); value > best)
            {
              r = trial;
              best = value;
            }
        }
      if (best > 0)
        return true;
    }
  return false;
}

void
_consensus (std::vector<ashift_guide> &lines, pixel_rect b, bool vertical)
{
  struct candidate
  {
    double x, y, z;
    std::size_t index;
  };
  std::vector<candidate> set;
  double total = 0;
  for (std::size_t i = 0; i < lines.size (); ++i)
    {
      const auto &guide = lines[i];
      if (!guide.selected || guide.vertical (b) != vertical)
        continue;
      const auto &[x, y, u, v] = guide.line;
      const double a = (y - v) * b.height, c = (u - x) * b.width,
                   r = std::hypot (a, c);
      set.push_back (
          { a / r, c / r, -(a * x * b.width + c * y * b.height) / r, i });
      total += guide.weight;
    }
  const int n = int (set.size ());
  if (n < 3)
    return;
  // use the same sequence of vanishing-point hypotheses on every replay
  std::mt19937 engine (1);
  std::vector<std::size_t> best, accepted;
  double epsilon = .01, step = 1, quality = 0;
  int rejected = 0, valid = 0;
  for (int run = 0; run < 250 + (n <= 5 ? n * n : 400); ++run)
    {
      const int i = run < 250 || n > 5 ? int (engine () % n) : (run - 250) / n;
      const int j = run < 250 || n > 5
                        ? (i + 1 + int (engine () % (n - 1))) % n
                        : (run - 250) % n;
      const auto &p = set[i], &q = set[j];
      const double x = p.y * q.z - p.z * q.y, y = p.z * q.x - p.x * q.z,
                   z = p.x * q.y - p.y * q.x;
      const double norm = std::hypot (x, y, z);
      if (norm > 0
          && !(z != 0 && x / z >= 0 && x / z <= b.width && y / z >= 0
               && y / z <= b.height))
        {
          ++valid;
          double score = 0;
          accepted = { p.index, q.index };
          for (const auto &k : set)
            {
              if (k.index == p.index || k.index == q.index)
                continue;
              const double d = std::abs (x * k.x + y * k.y + z * k.z) / norm;
              if (d >= epsilon)
                {
                  ++rejected;
                  continue;
                }
              const double weight = lines[k.index].weight / total;
              score += 1. / n + weight + (1 - d / epsilon) * n * weight;
              accepted.push_back (k.index);
            }
          if (run >= 250 && score > quality)
            {
              quality = score;
              best = accepted;
            }
        }
      if (run < 250 && (run + 1) % 50 == 0 && valid > 0)
        {
          epsilon *= std::pow (10., rejected < .6 * n * valid ? -step : step);
          step *= .5;
          rejected = valid = 0;
        }
    }
  for (auto &v : set)
    lines[v.index].selected = false;
  for (auto i : best)
    lines[i].selected = true;
}
}

std::vector<ashift_guide>
ashift_structure (const image_buffer &input, bool raw, bool edges, bool detail,
                  std::stop_token stop)
{
  const auto b = input.bounds ();
  if (b.width < 5 || b.height < 5)
    return {};
  check_canceled (stop);
  const auto image = (raw || detail) ? _enhance (input, raw, detail) : input;
  constexpr double scale = .99;
  const int width = int (std::ceil (b.width * scale)),
            height = int (std::ceil (b.height * scale));
  Halide::Runtime::Buffer<float> table (width, height - 1, 3);
  if (dt_hl_ashift_features_cpu (image.raw (), edges, table))
    throw std::runtime_error ("perspective structure analysis failed");
  std::vector<feature> features;
  for (int y = 0; y < height - 1; ++y)
    for (int i = 1; i <= int (table (0, y, 0)); ++i)
      features.push_back (
          { int (table (i, y, 0)), y, table (i, y, 1), table (i, y, 2) });
  if (features.empty ())
    return {};
  std::vector<feature *> lookup (std::size_t (width) * height);
  std::array<std::vector<feature *>, 1024> bins;
  const double peak
      = std::ranges::max_element (features, {}, &feature::strength)->strength;
  for (auto &p : features)
    {
      lookup[p.y * width + p.x] = &p;
      bins[std::min (1023, int (1024 * p.strength / peak))].push_back (&p);
    }
  const double log_tests
      = 2.5 * std::log10 (double (width) * height) + std::log10 (11.);
  const int minimum = int (-log_tests / std::log10 (.125));
  std::vector<ashift_guide> lines;
  std::vector<feature *> group;
  for (const auto &bin : std::views::reverse (bins))
    for (auto *seed : bin)
      {
        if (seed->used)
          continue;
        check_canceled (stop);
        const auto grow = [&] (double tolerance)
          {
            double direction = seed->angle, dx = std::cos (direction),
                   dy = std::sin (direction);
            seed->used = true;
            group = { seed };
            for (std::size_t k = 0; k < group.size (); ++k)
              {
                auto *current = group[k];
                for (int x = std::max (0, current->x - 1); x <= current->x + 1;
                     ++x)
                  for (int y = std::max (0, current->y - 1);
                       y <= current->y + 1; ++y)
                    {
                      auto *p = lookup[y * width + x];
                      if (!p || p->used
                          || std::cos (p->angle - direction)
                                 < std::cos (tolerance))
                        continue;
                      p->used = true;
                      group.push_back (p);
                      dx += std::cos (p->angle);
                      dy += std::sin (p->angle);
                      direction = std::atan2 (dy, dx);
                    }
              }
            return direction;
          };
        const auto direction = grow (precision);
        if (int (group.size ()) < minimum)
          continue;
        auto r = _fit (group, direction);
        if (group.size () < .7 * r.length () * r.width)
          {
            double first = 0, second = 0, count = 0;
            for (auto *p : group)
              {
                p->used = false;
                if (std::hypot (p->x - seed->x, p->y - seed->y) >= r.width)
                  continue;
                double delta = std::remainder (p->angle - seed->angle,
                                               2 * std::numbers::pi);
                first += delta;
                second += delta * delta;
                ++count;
              }
            const auto narrow = grow (
                2
                * std::sqrt (std::max (
                    0., second / count - first * first / (count * count))));
            if (group.size () < 2)
              continue;
            r = _fit (group, narrow);
          }
        const auto distance = [&] (double t)
          {
            return std::hypot (r.x + t * r.dx - seed->x,
                               r.y + t * r.dy - seed->y);
          };
        double radius = std::max (distance (r.lo), distance (r.hi));
        while (group.size () < .7 * r.length () * r.width
               && group.size () >= 2)
          {
            radius *= .75;
            std::erase_if (group,
                           [&] (feature *p)
                             {
                               if (std::hypot (p->x - seed->x, p->y - seed->y)
                                   <= radius)
                                 return false;
                               p->used = false;
                               return true;
                             });
            if (group.size () >= 2)
              r = _fit (group, direction);
          }
        if (group.size () < 2 || r.length () <= 0
            || !_improve (r, features, width, height, log_tests))
          continue;
        const auto at = [&] (double t)
          {
            return pixel_point{ (r.x + t * r.dx + .5) / scale,
                                (r.y + t * r.dy + .5) / scale };
          };
        const auto a = at (r.lo), z = at (r.hi);
        const auto border = [] (double a, double b, int extent)
          {
            return std::abs (a - b) < 1
                   && (std::max (a, b) < 2 || std::min (a, b) > extent - 3);
          };
        if (border (a.x, z.x, b.width) || border (a.y, z.y, b.height))
          continue;
        const bool selected = std::min (std::abs (r.dx), std::abs (r.dy)) < .5
                              && r.length () / scale > 5;
        lines.push_back ({ { float (a.x / b.width), float (a.y / b.height),
                             float (z.x / b.width), float (z.y / b.height) },
                           r.length () * r.width * r.probability,
                           selected,
                           selected });
      }
  for (bool vertical : { false, true })
    _consensus (lines, b, vertical);
  return lines;
}
}
