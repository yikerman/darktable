/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/retouch/tool.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

namespace dt::ops
{
bool
copies (const retouch_stroke &stroke)
{
  return stroke.algorithm == repair::clone || stroke.algorithm == repair::heal;
}

static mask_point
_offset (float x, float y)
{
  return { std::clamp (x, -1.f, 1.f), std::clamp (y, -1.f, 1.f) };
}

static float
_minor (const retouch_template &t)
{
  return t.kind == retouch_drawing::ellipse ? .707f * t.radius : t.radius;
}

mask_point
retouch_template::offset (mask_point target) const
{
  if (const auto *picked = std::get_if<retouch_pick> (&source))
    return _offset (picked->point.x - target.x, picked->point.y - target.y);
  if (const auto *delta = std::get_if<mask_point> (&source))
    return *delta;
  switch (kind)
    {
    case retouch_drawing::circle:
    case retouch_drawing::ellipse:
      return { radius, -_minor (*this) };
    case retouch_drawing::path:
      return { .02f, .02f };
    case retouch_drawing::brush:
      return { .01f, .01f };
    }
  std::unreachable ();
}

void
retouch_template::add_vertex (stroke &path, mask_point at) const
{
  if (path.knots.empty () || path.knots.back ().point != at)
    path.knots.push_back ({ at, copies (values) ? path_border : border, 0 });
}

static float
_angle (float x)
{
  return std::remainder (x, 2 * std::numbers::pi_v<float>);
}

static void
_turn (drawn_shape &shape, pixel_rect domain, float angle)
{
  if (auto *e = std::get_if<ellipse> (&shape))
    e->angle = _angle (e->angle + angle);
  else if (auto *line = std::get_if<stroke> (&shape))
    {
      const auto center = shape_center (shape, domain);
      const float c = std::cos (angle), s = std::sin (angle);
      const auto turn = [&] (mask_point &p)
        {
          const float x = (p.x - center.x) * domain.width,
                      y = (p.y - center.y) * domain.height;
          p = { center.x + (x * c - y * s) / domain.width,
                center.y + (x * s + y * c) / domain.height };
        };
      for (auto &k : line->knots)
        {
          turn (k.point);
          if (k.in)
            turn (*k.in);
          if (k.out)
            turn (*k.out);
        }
    }
}

drawn_shape
source_shape (const retouch_stroke &stroke, pixel_rect domain)
{
  auto shape = stroke.shape;
  _turn (shape, domain, stroke.angle);
  move_shape (shape, stroke.source.x, stroke.source.y);
  return shape;
}

std::optional<retouch_hit>
hit_stroke (const retouch_settings &values, int layer, pixel_rect domain,
            mask_point p)
{
  const auto &strokes = values.strokes;
  for (const auto part : { retouch_part::shape, retouch_part::source })
    for (std::size_t i = strokes.size (); i-- > 0;)
      {
        const auto &s = strokes[i];
        if (s.layer != layer || (part == retouch_part::source && !copies (s)))
          continue;
        if (shape_covers (part == retouch_part::shape
                              ? s.shape
                              : source_shape (s, domain),
                          domain, p))
          return retouch_hit{ i, part };
      }
  return {};
}

retouch_gesture::retouch_gesture (retouch_settings values, pixel_rect domain,
                                  const retouch_template &next, mask_point at)
    : base (std::move (values)), domain (domain), origin (at),
      grabbed{ base.strokes.size (), retouch_part::shape }, drawing (next),
      line{ .knots = {},
            .linear_falloff = next.kind == retouch_drawing::brush }
{
  if (copies (next.values))
    drawing->values.source = next.offset (origin);
}

retouch_gesture::retouch_gesture (retouch_settings values, pixel_rect domain,
                                  retouch_hit grabbed, mask_point at,
                                  retouch_motion motion)
    : base (std::move (values)), domain (domain), origin (at),
      grabbed (grabbed), motion (motion)
{
}

std::optional<retouch_settings>
retouch_gesture::update (mask_point p, float pressure, bool release)
{
  auto result = base;
  auto &strokes = result.strokes;
  if (!drawing)
    {
      auto &s = strokes.at (grabbed.index);
      if (motion != retouch_motion::move)
        {
          const bool source = grabbed.part == retouch_part::source;
          const auto center = shape_center (
              source ? source_shape (s, domain) : s.shape, domain);
          const auto direction = [&] (mask_point q)
            {
              return std::atan2 ((q.y - center.y) * domain.height,
                                 (q.x - center.x) * domain.width);
            };
          const float angle = direction (p) - direction (origin);
          if (!source || motion == retouch_motion::turn_both)
            turn_stroke (s, domain, angle);
          // the angle of the source counts from the shape
          if (motion == retouch_motion::turn)
            s.angle = _angle (s.angle + (source ? angle : -angle));
          return result;
        }
      const float dx = p.x - origin.x, dy = p.y - origin.y;
      if (grabbed.part == retouch_part::shape)
        move_shape (s.shape, dx, dy);
      else
        s.source = _offset (s.source.x + dx, s.source.y + dy);
      return result;
    }

  const auto &t = *drawing;
  const float side = std::min (domain.width, domain.height);
  const float dx = std::abs (p.x - origin.x) * domain.width / side,
              dy = std::abs (p.y - origin.y) * domain.height / side;
  auto s = t.values;
  auto &shape = s.shape;
  const float sample = 1 / side;
  if (copies (s)
      && (t.kind == retouch_drawing::circle
          || t.kind == retouch_drawing::ellipse))
    {
      const float angle = t.kind == retouch_drawing::circle
                              ? 0.f
                              : std::numbers::pi_v<float> / 2;
      shape = ellipse{ origin, t.radius, _minor (t), angle, t.border };
      if (p != origin)
        grabbed.part = retouch_part::source;
      if (grabbed.part == retouch_part::source)
        s.source = _offset (p.x - origin.x, p.y - origin.y);
    }
  else if (t.kind == retouch_drawing::circle)
    {
      const float r
          = std::hypot (dx, dy) < sample ? t.radius : std::hypot (dx, dy);
      shape = ellipse{ origin, r, r, 0, t.border };
    }
  else if (t.kind == retouch_drawing::ellipse)
    shape = ellipse{ origin, dx < sample ? t.radius : dx,
                     dy < sample ? t.radius : dy, 0, t.border };
  else
    {
      if (t.kind == retouch_drawing::path)
        {
          t.add_vertex (line, p);
          shape = line;
          std::get<stroke> (shape).closed = true;
        }
      else if (release)
        shape = t.tip.finish (line);
      else
        {
          last_pressure = pressure;
          line.knots.push_back (t.tip.sample (p, pressure));
          shape = line;
        }
      if (!valid_shape (shape))
        return {};
    }

  strokes.push_back (std::move (s));
  return result;
}

void
retouch_gesture::remember_source (retouch_template &next) const
{
  // a source dragged on one shape does not move the reference for the next
  if (copies (drawing->values))
    {
      const auto *pick = std::get_if<retouch_pick> (&drawing->source);
      if (!pick || !pick->fixed)
        next.source = drawing->values.source;
    }
}

std::optional<retouch_settings>
retouch_gesture::close_path (stroke path)
{
  path.closed = true;
  for (std::size_t i = 0; i < path.knots.size (); ++i)
    masks::smooth (path, i);
  if (!valid_shape (path))
    return {};
  auto s = drawing->values;
  s.shape = std::move (path);
  base.strokes.push_back (std::move (s));
  return std::move (base);
}

std::optional<retouch_settings>
retouch_gesture::adjust_brush (const retouch_template &next)
{
  drawing->tip = next.tip;
  drawing->values.opacity = next.values.opacity;
  const auto point = line.knots.back ().point;
  line.knots.pop_back ();
  return update (point, last_pressure);
}

void
resize_stroke (retouch_stroke &stroke, pixel_rect domain, float factor)
{
  auto &shape = stroke.shape;
  // stop where a shape covers the image or little more than a sample
  const auto area = shape_area (shape, domain);
  if (!area
      || (factor > 1 ? *area == domain : area->width * area->height <= 4))
    return;
  scale_shape (shape, domain, factor);
}

void
soften_stroke (retouch_stroke &stroke, float factor)
{
  constexpr float least = .0005f, most = 1;
  auto &shape = stroke.shape;
  if (auto *e = std::get_if<ellipse> (&shape))
    e->border = std::clamp (std::max (e->border, least) * factor, least, most);
  else if (auto *line = std::get_if<dt::stroke> (&shape))
    {
      for (auto &k : line->knots)
        if (line->closed)
          k.radius
              = std::clamp (std::max (k.radius, least) * factor, least, most);
        else
          k.hardness = std::clamp (
              1 - std::max (1 - k.hardness, least) * factor, 0.f, 1.f);
    }
}

void
turn_stroke (retouch_stroke &stroke, pixel_rect domain, float angle)
{
  _turn (stroke.shape, domain, angle);
}
}
