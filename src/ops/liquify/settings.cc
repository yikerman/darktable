/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "settings.h"
#include "ir/operation_definition.hpp"

#include <numbers>
#include <optional>

namespace dt::ops
{
namespace
{
using coordinate = std::complex<double>;

bool
_round_trips (const warp_node &local, const warp_node &stored,
              const control_projection &path)
{
  const auto same = [&] (coordinate input, coordinate original)
    {
      return path.round_trips ({ input.real (), input.imag () },
                               { original.real (), original.imag () },
                               control_units::long_side);
    };
  const coordinate a = local.point, b = stored.point;
  return same (a, b)
         && same (a + coordinate (local.radius),
                  b + coordinate (stored.radius))
         && same (a + coordinate (local.strength),
                  b + coordinate (stored.strength))
         && (local.segment != warp_segment::curve
             || (same (local.first, stored.first)
                 && same (local.second, stored.second)));
}
}

warp_node
warp_node::mapped (const std::function<pixel_point (pixel_point)> &map) const
{
  const auto convert = [&] (coordinate point)
    {
      const auto q = map ({ point.real (), point.imag () });
      return coordinate{ q.x, q.y };
    };
  // subtract endpoints before narrowing. a projective warp can put
  // both ends of a nonzero radius in the same float
  const coordinate p = point;
  const auto origin = convert (p);
  auto result = *this;
  result.radius = convert (p + coordinate (radius)) - origin;
  result.strength = convert (p + coordinate (strength)) - origin;
  result.point = origin;
  if (segment == warp_segment::curve)
    {
      result.first = convert (first);
      result.second = convert (second);
    }
  return result;
}

liquify_settings
liquify_settings::in (control_space to, const control_projection &path) const
{
  const std::function<pixel_point (pixel_point)> convert = [&] (pixel_point p)
    { return path.convert (p, to, control_units::long_side); };
  auto result = *this;
  for (auto &n : result.nodes)
    if (n.coordinates != to)
      {
        const auto local = n;
        n = n.mapped (convert);
        n.coordinates = to;
        if (to == control_space::original && !_round_trips (local, n, path))
          n = local;
      }
  return result;
}

warp_node
mix_warps (const warp_node &a, const warp_node &b, warp_point position,
           float t)
{
  constexpr float pi = std::numbers::pi_v<float>;
  float from = std::arg (a.strength), to = std::arg (b.strength);
  if (from > 0 && to < -pi / 2)
    to += 2 * pi;
  else if (from < -pi / 2 && to > 0)
    from += 2 * pi;
  return { .segment = b.segment,
           .mode = a.mode,
           .point = position,
           .radius = std::lerp (std::abs (a.radius), std::abs (b.radius), t),
           .strength = std::polar (
               std::lerp (std::abs (a.strength), std::abs (b.strength), t),
               std::lerp (from, to, t)),
           .center = std::lerp (a.center, b.center, t),
           .feather = std::lerp (a.feather, b.feather, t) };
}

warp_point
curve_point (warp_point start, const warp_node &end, float t)
{
  const float u = 1 - t;
  return u * u * u * start + 3 * u * u * t * end.first
         + 3 * u * t * t * end.second + t * t * t * end.point;
}

void
warp_stamps (const liquify_settings &p,
             const std::function<void (const warp_node &, bool)> &emit)
{
  for (std::size_t i = 0; i < p.nodes.size (); ++i)
    {
      const auto &b = p.nodes[i];
      if (b.segment == warp_segment::start)
        {
          if (i + 1 == p.nodes.size ()
              || p.nodes[i + 1].segment == warp_segment::start)
            emit (b, false);
          continue;
        }
      const auto &a = p.nodes[i - 1];
      // sample the path by arc length, including the start of each segment
      // exactly once (iop/liquify.c:1720)
      std::array<warp_point, 100> points;
      const int count = b.segment == warp_segment::curve ? 100 : 2;
      points[0] = a.point;
      for (int j = 1; j < count - 1; ++j)
        points[j] = curve_point (a.point, b, j * .01f);
      points[count - 1] = b.point;
      double length = 0;
      for (int j = 1; j < count; ++j)
        length += std::abs (points[j] - points[j - 1]);
      double at = 0, begin = 0;
      for (int j = 1; j < count; ++j)
        {
          const auto delta = points[j] - points[j - 1];
          const double end = begin + std::abs (delta);
          while (at < end)
            {
              auto n = mix_warps (
                  a, b,
                  points[j - 1] + delta * float ((at - begin) / (end - begin)),
                  float (at / length));
              emit (n, true);
              const double next = at + .1 * std::abs (n.radius);
              if (!(next > at))
                throw std::length_error ("unrepresentable liquify path");
              at = next;
            }
          begin = end;
        }
    }
}

float
warp_stamp::weight (int index) const
{
  if (index == 0)
    return 1;
  if (index >= length ())
    return 0;
  // preserve the reference's upper-sample origin for interpolation of
  // the intensity table (iop/liquify.c:873-879)
  const double x = double (index) / length ();
  const auto sample = [&] (int i)
    {
      const double t = double (i) / (length () + 2), u = 1 - t;
      return std::pair{ 3 * t * u * (u * center + t * feather) + t * t * t,
                        u * u * (1 + 2 * t) };
    };
  int lo = 0, hi = length () + 1;
  while (hi - lo > 1)
    {
      const int mid = (lo + hi) / 2;
      (sample (mid).first < x ? lo : hi) = mid;
    }
  const auto [x0, y0] = sample (lo);
  const auto [x1, y1] = sample (hi);
  return float (y1 + (y1 - y0) * std::min (1., (x - x0) / (x1 - x0)));
}

static std::vector<warp_stamp>
_warp_map (const liquify_settings &p, input_area frame, output_area window,
           const std::function<void (std::size_t)> *retain)
{
  std::vector<warp_stamp> stamps;
  const float scale = std::max (frame.width, frame.height);
  warp_stamps (
      p,
      [&] (const warp_node &n, bool along)
        {
          const auto position = n.point * scale;
          const double x = double (frame.x) + std::round (position.real ()),
                       y = double (frame.y) + std::round (position.imag ());
          const double r = std::round (std::abs (n.radius) * scale);
          if (r == 0 || x + r < window.x || x - r >= window.x + window.width
              || y + r < window.y || y - r >= window.y + window.height)
            return;
          if (r > INT_MAX / warp_stamp::oversample - 1 || x < INT_MIN
              || x > INT_MAX || y < INT_MIN || y > INT_MAX)
            throw std::length_error ("unrepresentable liquify stamp");
          const auto strength = n.strength * (scale * (along ? .05f : .5f));
          const bool linear = n.mode == warp_mode::linear;
          const float radial = n.mode == warp_mode::grow ? -1.f : 1.f;
          if (retain && stamps.size () == stamps.capacity ())
            {
              const auto extra = std::max (std::size_t{ 1 }, stamps.size ());
              (*retain) (extra * sizeof (warp_stamp));
              stamps.reserve (stamps.size () + extra);
            }
          stamps.push_back (
              { int (x), int (y), int (r), linear ? -strength : warp_point{},
                linear ? 0.f : radial * std::abs (strength) / float (r),
                n.center, n.feather });
        });
  return stamps;
}

std::vector<warp_stamp>
warp_map (const liquify_settings &p, input_area frame, output_area window)
{
  return _warp_map (p, frame, window, nullptr);
}

static input_area
_needs (const liquify_settings &p, const operation_frame &frame,
        output_area window)
{
  const auto stamps = warp_map (p, frame.bounds, window);
  if (stamps.empty ())
    return next (window);
  double reach = 3;
  for (const auto &s : stamps)
    reach += std::abs (s.translation) + std::abs (s.radial) * s.radius;
  return around (window, std::int64_t (std::ceil (reach)), frame);
}

static operation_memory
_memory (const liquify_settings &p, const operation_frame &frame)
{
  const auto f = frame.bounds;
  const auto stamps = warp_map (p, f, tag<space::output> (f));
  if (stamps.empty ())
    return {};
  const std::size_t nx = (f.width + 63LL) / 64, ny = (f.height + 63LL) / 64;
  std::size_t words = nx * ny + 1;
  for (const auto &s : stamps)
    {
      const std::size_t axis = 2 * s.radius / 64 + 2;
      words += s.length () + 7 + std::min (nx, axis) * std::min (ny, axis);
    }
  return { .fixed_bytes = 2
                              * (words * sizeof (float)
                                 + stamps.size () * sizeof (warp_stamp))
                          + (nx * ny + 1) * sizeof (int),
           .managed_bytes_per_pixel = 4 * sizeof (float) };
}

namespace
{
// one projection can evaluate the same bilinear cell many times
struct warp_field
{
  const std::vector<warp_stamp> &stamps;
  struct cell
  {
    coordinate origin, a, b, c, d;
  };
  std::optional<cell> last{};

  coordinate
  displacement (double x, double y) const
  {
    warp_point sum{};
    for (const auto &s : stamps)
      {
        const warp_point d{ float (x - s.x), float (y - s.y) };
        if (std::abs (d) < s.radius)
          sum += s.weight (int (
                     std::round (std::sqrt (std::norm (d)) * s.oversample)))
                 * (s.translation + s.radial * d);
      }
    return coordinate (sum);
  }

  coordinate
  operator() (coordinate q)
  {
    const double x = std::floor (q.real ()), y = std::floor (q.imag ());
    const coordinate origin{ x, y };
    if (q == origin)
      return q + displacement (x, y);
    if (!last || last->origin != origin)
      last = cell{ origin, displacement (x, y), displacement (x + 1, y),
                   displacement (x, y + 1), displacement (x + 1, y + 1) };
    const double u = q.real () - x, v = q.imag () - y;
    return q
           + ((1 - v) * ((1 - u) * last->a + u * last->b)
              + v * ((1 - u) * last->c + u * last->d));
  }
};

double
_cross (coordinate a, coordinate b)
{
  return std::imag (std::conj (a) * b);
}

// a fold can trap Newton's method at a nonzero minimum. a boundary that
// winds an odd number of times around the goal encloses a preimage. shared
// edges cancel, so one half must still have odd parity after a split
coordinate
_bisect (warp_field &source, coordinate goal)
{
  double segments = 1;
  const auto encloses = [&] (coordinate q, double width, double height)
    {
      auto a = source (q) - goal;
      bool odd = false;
      for (const coordinate edge :
           { coordinate{ width, 0 }, coordinate{ 0, height },
             coordinate{ -width, 0 }, coordinate{ 0, -height } })
        {
          const double n = std::clamp (std::abs (edge), 1., segments);
          const auto step = edge / n;
          for (double i = 0; i < n; ++i)
            {
              q += step;
              const auto b = source (q) - goal;
              if ((a.imag () > 0) != (b.imag () > 0)
                  && _cross (a, b) * (b.imag () - a.imag ()) > 0)
                odd = !odd;
              a = b;
            }
        }
      return odd;
    };
  const coordinate center{ std::round (goal.real ()),
                           std::round (goal.imag ()) };
  // start with chords. the boundary is exact at one segment per cell
  for (;; segments *= 2)
    {
      // once the square surrounds all stamps its boundary is unchanged
      double r = 1;
      while (!encloses (center - coordinate{ r, r }, 2 * r, 2 * r))
        r *= 2;
      auto q = center - coordinate{ r, r };
      for (double h = r; h > 1e-12; h *= .5)
        {
          if (!encloses (q, h, 2 * h))
            q += h;
          if (!encloses (q, h, h))
            q += coordinate{ 0, h };
        }
      if (segments >= 2 * r || std::norm (source (q) - goal) < 1e-12)
        return q;
    }
}

frame_change
_geometry (const liquify_settings &p, const operation_frame &frame)
{
  auto stamps = std::make_shared<const std::vector<warp_stamp>> (
      _warp_map (p, frame.bounds, tag<space::output> (frame.bounds),
                 frame.retain_geometry));
  if (stamps->empty ())
    return unchanged (frame.bounds);
  return {
    .bounds = tag<space::output> (frame.bounds),
    .forward = [stamps] (point_in<space::input> a) -> point_in<space::output>
      {
        warp_field source{ *stamps };
        const coordinate goal{ a.x, a.y };
        const auto solve = [&] (coordinate q)
          {
            for (int i = 0; i < 24; ++i)
              {
                const auto origin = source (q), error = origin - goal;
                if (std::norm (error) < 1e-14)
                  break;
                constexpr double h = 1e-4;
                const auto dx = (source (q + h) - origin) / h,
                           dy = (source (q + coordinate{ 0, h }) - origin) / h;
                const auto det = _cross (dx, dy);
                auto step = std::abs (det) < 1e-8
                                ? error
                                : coordinate{ _cross (error, dy),
                                              _cross (dx, error) }
                                      / det;
                for (int k = 0;
                     std::norm (source (q - step) - goal) >= std::norm (error);
                     ++k)
                  {
                    if (k == 8)
                      return q;
                    step *= .5;
                  }
                q -= step;
              }
            return q;
          };
        auto q = solve (goal);
        if (std::norm (source (q) - goal) > 1e-12)
          {
            const auto center
                = [] (const warp_stamp &s) { return coordinate (s.x, s.y); };
            const auto closest = std::ranges::min_element (
                *stamps, {},
                [&] (const auto &s) { return std::norm (goal - center (s)); });
            q = solve (center (*closest));
            // refine near a split where roundoff can change the parity
            if (std::norm (source (q) - goal) > 1e-12)
              q = solve (_bisect (source, goal));
          }
        return { q.real (), q.imag () };
      },
    .reverse = [stamps] (point_in<space::output> a) -> point_in<space::input>
      {
        const auto p = warp_field{ *stamps }({ a.x, a.y });
        return { p.real (), p.imag () };
      }
  };
}

using n = warp_node;
member_of<n>
_pair (warp_point n::*member)
{
  return { member, [] (warp_point z)
             { return std::vector<float>{ z.real (), z.imag () }; },
           [] (const std::vector<float> &values, warp_point &z)
             {
               if (values.size () != 2)
                 return false;
               z = { values[0], values[1] };
               return std::abs (z) <= 8.f;
             } };
}

std::vector<field<n>>
_fields ()
{
  return { { .key = "segment",
             .value = &n::segment,
             .label = N_ ("segment"),
             .choices = { N_ ("point"), N_ ("line"), N_ ("curve") } },
           { .key = "mode",
             .value = &n::mode,
             .label = N_ ("warp"),
             .choices
             = { N_ ("linear"), N_ ("radial grow"), N_ ("radial shrink") } },
           { .key = "joint",
             .value = &n::joint,
             .label = N_ ("node"),
             .choices = { N_ ("cusp"), N_ ("smooth"), N_ ("symmetrical"),
                          N_ ("autosmooth") } },
           { .key = "coordinates",
             .value = &n::coordinates,
             .label = N_ ("coordinates"),
             .choices = { N_ ("module input"), N_ ("original image") },
             .hidden = true },
           { "point", _pair (&n::point), N_ ("position") },
           { "radius", _pair (&n::radius), N_ ("radius") },
           { "strength", _pair (&n::strength), N_ ("strength") },
           { "first", _pair (&n::first), N_ ("first control") },
           { "second", _pair (&n::second), N_ ("second control") },
           { "center", &n::center, N_ ("hardness (center)") },
           { "feather", &n::feather, N_ ("hardness (feather)") } };
}
}
using s = liquify_settings;
extern const operation_spec liquify_spec = operation_definition<s>{
  .label = N_ ("liquify"),
  .model = color_model::rgb,
  .fields = { { .key = "nodes",
                .value = { &s::nodes, _fields () },
                .label = N_ ("nodes") } },
  .needs = _needs,
  .memory = _memory,
  .geometry = _geometry,
  .blend_geometry = true,
  .project = [] (const s &p, const control_projection &path)
    { return p.in (control_space::input, path); },
  .valid =
      [] (const s &p)
    {
      return p.nodes.size () <= s::limit
             && (p.nodes.empty ()
                 || p.nodes.front ().segment == warp_segment::start)
             && std::ranges::all_of (
                 p.nodes, [] (const warp_node &node)
                   { return std::abs (node.radius) >= 1.f / 65536; });
    },
  .order = 18,
  .upgrades
  = { [] (operation_fields &fields)
        {
          for (auto &n :
               std::get<std::vector<operation_record>> (fields.at ("nodes")))
            n.fields.emplace ("coordinates", int (control_space::input));
        } }
};
}
