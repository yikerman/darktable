/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/masks/shape_tool.hpp"
#include "ui/masks/outline.hpp"

#include <cmath>
#include <numbers>

namespace dt::masks
{
mask_point
coordinates::normalize (pixel_point p) const
{
  return stage.normalize (screen.reverse (p));
}
pixel_point
coordinates::project (mask_point p) const
{
  return screen.forward (stage.forward (p));
}

namespace
{
mask_point
_offset (mask_point p, double x, double y, pixel_rect d)
{
  const auto side = std::min (d.width, d.height);
  return { float (p.x + x * side / d.width),
           float (p.y + y * side / d.height) };
}

mask_point
_radial (mask_point center, double radius, double angle, pixel_rect d)
{
  return _offset (center, radius * std::cos (angle), radius * std::sin (angle),
                  d);
}

double
_area (const stroke &path)
{
  double area = 0;
  auto a = path.knots.back ().point;
  for (const auto &k : path.knots)
    {
      area += double (a.x) * k.point.y - double (a.y) * k.point.x;
      a = k.point;
    }
  return area;
}

mask_point
_normal (const stroke &s, std::size_t i)
{
  const auto &k = s.knots[i];
  auto a = k.in.value_or (
      s.knots[(i + s.knots.size () - 1) % s.knots.size ()].point);
  auto b = k.out.value_or (s.knots[(i + 1) % s.knots.size ()].point);
  return { b.y - a.y, a.x - b.x };
}

void
_handles (const drawn_shape &shape, pixel_rect d, const auto &show)
{
  using enum grip;
  constexpr double quarter = std::numbers::pi / 2;
  if (const auto *s = std::get_if<stroke> (&shape))
    {
      const auto winding = _area (*s) < 0 ? -1 : 1;
      for (std::size_t i = 0; i < s->knots.size (); ++i)
        {
          const auto &k = s->knots[i];
          show (handle{ node, i }, k.point, k.point);
          if (k.in)
            show (handle{ inward, i }, *k.in, k.point);
          if (k.out)
            show (handle{ outward, i }, *k.out, k.point);
          const auto normal = _normal (*s, i);
          const auto direction = s->closed ? std::atan2 (normal.y * d.width,
                                                         normal.x * d.height)
                                           : -quarter;
          show (handle{ border, i },
                _radial (k.point, winding * k.radius, direction, d), k.point);
        }
    }
  else if (const auto *e = std::get_if<ellipse> (&shape))
    {
      for (int i = 0; i < 4; ++i)
        show (handle{ i % 2 ? vertical : horizontal },
              _radial (e->center, i % 2 ? e->ry : e->rx,
                       e->angle + i * quarter, d),
              e->center);
      show (handle{ border },
            _radial (e->center,
                     e->rx + e->border * (e->proportional ? e->rx : 1),
                     e->angle, d),
            e->center);
      show (handle{ rotate },
            _radial (e->center, e->ry + .04, e->angle - quarter, d),
            e->center);
    }
  else
    {
      const auto &g = std::get<gradient> (shape);
      show (handle{ body }, g.center, g.center);
      show (handle{ rotate }, _radial (g.center, .15, g.angle, d), g.center);
      show (handle{ border },
            _radial (g.center, g.width, g.angle - quarter, d), g.center);
    }
}

double
_distance (pixel_point a, pixel_point b)
{
  return std::hypot (a.x - b.x, a.y - b.y);
}
}

void
include_handles (canvas_limits &limits, const drawn_shape &shape,
                 const edit_projection &stage, pixel_rect shown)
{
  _handles (shape, stage.bounds,
            [&] (handle hit, mask_point point, mask_point)
              {
                if (hit.part == grip::border
                    && !std::holds_alternative<gradient> (shape))
                  return;
                const auto p = stage.forward (point);
                const double x = (p.x - shown.x + .5) / shown.width,
                             y = (p.y - shown.y + .5) / shown.height;
                // a singular projection cannot grant unbounded travel
                if (!(std::abs (x) < 32 && std::abs (y) < 32))
                  return;
                constexpr double margin = .03;
                if (x < 0)
                  limits.left = std::max (limits.left, .5 - x + margin);
                if (x > 1)
                  limits.right = std::max (limits.right, x - .5 + margin);
                if (y < 0)
                  limits.top = std::max (limits.top, .5 - y + margin);
                if (y > 1)
                  limits.bottom = std::max (limits.bottom, y - .5 + margin);
              });
}

std::optional<handle>
locate (const drawn_shape &shape, const coordinates &view, pixel_point cursor)
{
  const pixel_rect d = view.stage.bounds;
  std::optional<handle> result;
  double best = 8;
  _handles (shape, d,
            [&] (handle hit, mask_point point, mask_point)
              {
                const auto distance = _distance (view.project (point), cursor);
                if (distance < best)
                  {
                    best = distance;
                    result = hit;
                  }
              });
  if (result)
    return result;
  if (const auto *s = std::get_if<stroke> (&shape))
    {
      const auto &knots = s->knots;
      for (std::size_t i = 0; i + 1 < knots.size () + s->closed; ++i)
        {
          const auto &a = knots[i], &b = knots[(i + 1) % knots.size ()];
          auto left = view.project (a.point);
          for (const auto &v : stroke_outline ({ { a, b } }, d))
            {
              const auto right
                  = view.project ({ (v.x + .5f - d.x) / d.width,
                                    (v.y + .5f - d.y) / d.height });
              const double dx = right.x - left.x, dy = right.y - left.y;
              const double length = dx * dx + dy * dy;
              if (length > 0)
                {
                  const double t = std::clamp (
                      ((cursor.x - left.x) * dx + (cursor.y - left.y) * dy)
                          / length,
                      0., 1.);
                  const auto distance = _distance (
                      cursor, { left.x + t * dx, left.y + t * dy });
                  if (distance < best)
                    {
                      best = distance;
                      result = handle{ grip::segment, i };
                    }
                }
              left = right;
            }
        }
    }
  if (!result && shape_covers (shape, d, view.normalize (cursor)))
    result = handle{ grip::body };
  return result;
}

double
path_size (const stroke &path)
{
  return .5 * std::sqrt (std::abs (_area (path)));
}

void
paint_brush (cairo_t *cr, const stroke &line, const coordinates &view)
{
  const auto &tip = line.knots.back ();
  const auto center = view.project (tip.point);
  const auto edge
      = view.project (_offset (tip.point, tip.radius, 0, view.stage.bounds));
  const double radius = _distance (center, edge);
  cairo_save (cr);
  cairo_set_line_join (cr, CAIRO_LINE_JOIN_ROUND);
  cairo_set_line_cap (cr, CAIRO_LINE_CAP_ROUND);
  const auto &knots = line.knots;
  auto p = view.project (knots.front ().point);
  cairo_move_to (cr, p.x, p.y);
  for (std::size_t i = 1; i < knots.size (); ++i)
    {
      const auto &a = knots[i - 1], &b = knots[i];
      p = view.project (b.point);
      cairo_line_to (cr, p.x, p.y);
      const auto solid = a.radius * a.hardness;
      if (i + 1 == knots.size () || solid != b.radius * b.hardness
          || a.density != b.density)
        {
          cairo_set_line_width (cr, 2 * radius * solid / tip.radius);
          cairo_set_source_rgba (cr, 0, 0, 0, .6 * a.density);
          cairo_stroke (cr);
          cairo_move_to (cr, p.x, p.y);
        }
    }
  cairo_new_sub_path (cr);
  cairo_arc (cr, center.x, center.y, radius * tip.hardness, 0,
             2 * std::numbers::pi);
  cairo_set_source_rgba (cr, 1, 1, 1, .9 * tip.density);
  cairo_fill_preserve (cr);
  cairo_set_source_rgba (cr, .8, .8, .8, .8);
  cairo_set_line_width (cr, 3);
  cairo_stroke (cr);
  constexpr std::array dash{ 4., 4. };
  cairo_set_dash (cr, dash.data (), dash.size (), 0);
  cairo_arc (cr, center.x, center.y, radius, 0, 2 * std::numbers::pi);
  cairo_stroke (cr);
  cairo_restore (cr);
}

void
paint_handles (cairo_t *cr, const drawn_shape &shape, const coordinates &view,
               std::optional<pixel_point> cursor)
{
  const auto d = view.stage.bounds;
  cairo_save (cr);
  constexpr std::array dash{ 4., 4. };
  cairo_set_dash (cr, dash.data (), dash.size (), 0);
  if (const auto *s = std::get_if<stroke> (&shape); s && s->closed)
    {
      const auto vertices = stroke_outline (*s, d);
      const auto n = vertices.size () - 1;
      const auto winding = _area (*s) < 0 ? -1 : 1;
      for (std::size_t i = 0; i < n; ++i)
        {
          const auto &a = vertices[(i + n - 1) % n],
                     &b = vertices[(i + 1) % n], &v = vertices[i];
          const auto angle = std::atan2 (a.x - b.x, b.y - a.y);
          const auto p = view.project (
              { (v.x + .5f - d.x + winding * v.radius * std::cos (angle))
                    / d.width,
                (v.y + .5f - d.y + winding * v.radius * std::sin (angle))
                    / d.height });
          cairo_line_to (cr, p.x, p.y);
        }
      cairo_close_path (cr);
      paint_trace (cr, .75);
    }
  else if (const auto *e = std::get_if<ellipse> (&shape))
    {
      auto outer = *e;
      outer.rx += e->border * (e->proportional ? e->rx : 1);
      outer.ry += e->border * (e->proportional ? e->ry : 1);
      trace_shape (cr, outer, view.stage, view.screen);
      paint_trace (cr, .75);
    }
  cairo_restore (cr);
  _handles (
      shape, view.stage.bounds,
      [&] (handle hit, mask_point point, mask_point anchor)
        {
          const auto p = view.project (point);
          if (std::holds_alternative<stroke> (shape) && hit.part != grip::node
              && (!cursor
                  || (_distance (p, *cursor) > 14
                      && _distance (view.project (anchor), *cursor) > 18)))
            return;
          if (hit.part == grip::inward || hit.part == grip::outward
              || hit.part == grip::rotate)
            {
              const auto q = view.project (anchor);
              cairo_move_to (cr, q.x, q.y);
              cairo_line_to (cr, p.x, p.y);
              paint_trace (cr, .5);
            }
          if (hit.part == grip::inward || hit.part == grip::outward)
            cairo_arc (cr, p.x, p.y, 3, 0, 2 * std::numbers::pi);
          else
            cairo_rectangle (cr, p.x - 3, p.y - 3, 6, 6);
          cairo_set_source_rgba (cr, 1, 1, 1, .72);
          cairo_fill_preserve (cr);
          cairo_set_source_rgba (cr, 0, 0, 0, .8);
          cairo_set_line_width (cr, 1);
          cairo_stroke (cr);
        });
}

void
scale_path (stroke &s, float factor)
{
  const double area = _area (s);
  const double size = std::sqrt (std::abs (area));
  if (!area || (factor < 1 && size < .001) || (factor > 1 && size > 2))
    return;
  double x = 0, y = 0;
  auto a = s.knots.back ().point;
  for (const auto &k : s.knots)
    {
      auto b = k.point;
      const double weight = double (a.x) * b.y - double (a.y) * b.x;
      x += weight * (a.x + b.x);
      y += weight * (a.y + b.y);
      a = b;
    }
  const auto scale = [cx = float (x / (3 * area)), cy = float (y / (3 * area)),
                      factor] (mask_point &p)
    {
      p.x = std::lerp (cx, p.x, factor);
      p.y = std::lerp (cy, p.y, factor);
    };
  for (auto &k : s.knots)
    {
      scale (k.point);
      if (k.in)
        scale (*k.in);
      if (k.out)
        scale (*k.out);
    }
}

handle
insert (stroke &s, std::size_t segment, mask_point p)
{
  const auto &a = s.knots[segment],
             &b = s.knots[(segment + 1) % s.knots.size ()];
  mask_knot k{ p, (a.radius + b.radius) * .5f, (a.hardness + b.hardness) * .5f,
               (a.density + b.density) * .5f };
  const bool curved = a.out || b.in;
  s.knots.insert (s.knots.begin () + segment + 1, k);
  if (curved)
    smooth (s, segment + 1);
  return { grip::node, segment + 1 };
}

bool
erase (stroke &s, handle hit)
{
  if (hit.part == grip::inward || hit.part == grip::outward)
    smooth (s, hit.index);
  else if (hit.part == grip::node && s.knots.size () > (s.closed ? 3u : 1u))
    s.knots.erase (s.knots.begin () + hit.index);
  else
    return false;
  return true;
}

handle
press (drawn_shape &shape, handle hit, mask_point at, GdkModifierType mods)
{
  if (hit.part == grip::segment && (mods & GDK_SHIFT_MASK))
    return insert (std::get<stroke> (shape), hit.index, at);
  if (hit.part == grip::node && (mods & GDK_CONTROL_MASK))
    {
      auto &s = std::get<stroke> (shape);
      auto &k = s.knots[hit.index];
      if (k.in || k.out)
        {
          k.in.reset ();
          k.out.reset ();
        }
      else
        smooth (s, hit.index);
    }
  return hit;
}

void
toggle_border (ellipse &e)
{
  const float r = std::min (e.rx, e.ry);
  e.border *= e.proportional ? r : 1 / r;
  e.proportional = !e.proportional;
}

void
turn (drawn_shape &shape, pixel_rect domain, double angle)
{
  if (auto *e = std::get_if<ellipse> (&shape))
    e->angle += angle;
  else if (auto *g = std::get_if<gradient> (&shape))
    g->angle += angle;
  else
    {
      const auto center = shape_center (shape, domain);
      const double c = std::cos (angle), s = std::sin (angle);
      const auto rotate = [&] (mask_point &p)
        {
          const double x = (p.x - center.x) * domain.width,
                       y = (p.y - center.y) * domain.height;
          p = { float (center.x + (x * c - y * s) / domain.width),
                float (center.y + (x * s + y * c) / domain.height) };
        };
      for (auto &k : std::get<stroke> (shape).knots)
        {
          rotate (k.point);
          if (k.in)
            rotate (*k.in);
          if (k.out)
            rotate (*k.out);
        }
    }
}

void
drag (drawn_shape &shape, handle hit, pixel_rect domain, mask_point start,
      mask_point end, GdkModifierType mods)
{
  using enum grip;
  const float side = std::min (domain.width, domain.height);
  const auto radius = [&] (mask_point p)
    {
      return std::hypot ((p.x - end.x) * domain.width,
                         (p.y - end.y) * domain.height)
             / side;
    };
  const float dx = end.x - start.x, dy = end.y - start.y;
  if (hit.part == body || hit.part == segment || hit.part == rotate)
    {
      if (hit.part == rotate || (mods & GDK_CONTROL_MASK))
        {
          const auto center = shape_center (shape, domain);
          const auto angle = [&] (mask_point p)
            {
              return std::atan2 ((p.y - center.y) * domain.height,
                                 (p.x - center.x) * domain.width);
            };
          turn (shape, domain, angle (end) - angle (start));
        }
      else
        move_shape (shape, dx, dy);
      return;
    }
  if (auto *s = std::get_if<stroke> (&shape))
    {
      auto &k = s->knots[hit.index];
      if (hit.part == node)
        {
          auto shift = [&] (mask_point &p)
            {
              p.x += dx;
              p.y += dy;
            };
          shift (k.point);
          if (k.in)
            shift (*k.in);
          if (k.out)
            shift (*k.out);
        }
      else if (hit.part == border)
        k.radius = std::max (.00005f, radius (k.point));
      else
        {
          auto &p = hit.part == inward ? k.in : k.out;
          auto &q = hit.part == inward ? k.out : k.in;
          p = end;
          if (!(mods & GDK_SHIFT_MASK))
            q = { 2 * k.point.x - end.x, 2 * k.point.y - end.y };
        }
    }
  else if (auto *e = std::get_if<ellipse> (&shape))
    {
      const auto r = std::max (.001f, radius (e->center));
      if (hit.part == border)
        e->border
            = std::max (.001f, r - e->rx) / (e->proportional ? e->rx : 1);
      else if (e->rx == e->ry)
        e->rx = e->ry = r;
      else if (hit.part == horizontal)
        e->rx = r;
      else
        e->ry = r;
    }
  else
    {
      auto &g = std::get<gradient> (shape);
      g.width = std::max (.001f, radius (g.center));
    }
}

void
softness (drawn_shape &shape, float factor)
{
  if (auto *s = std::get_if<stroke> (&shape))
    for (auto &k : s->knots)
      {
        if (s->closed)
          k.radius = std::clamp (k.radius * factor, .0005f, .5f);
        else
          k.hardness = std::clamp (k.hardness * factor, .001f, 1.f);
      }
  else if (auto *e = std::get_if<ellipse> (&shape))
    e->border = std::max (.001f, e->border * factor);
  else
    std::get<gradient> (shape).width *= factor;
}
}
