/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/retouch/tool.h"
#include "ops/retouch/settings.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace dt::ops
{
retouch_template::retouch_template ()
    : values{ defaults (operation ("retouch").fields.front ().record) }
{
}

std::vector<operation_record> &
retouch_strokes (operation_values &values)
{
  return std::get<std::vector<operation_record>> (
      values.fields.at ("strokes"));
}

const std::vector<operation_record> &
retouch_strokes (const operation_values &values)
{
  return values.get<std::vector<operation_record>> ("strokes");
}

bool
copies (const operation_record &stroke)
{
  const auto algorithm = repair (stroke.get<std::int32_t> ("algorithm"));
  return algorithm == repair::clone || algorithm == repair::heal;
}

static drawn_shape &
_shape (operation_record &stroke)
{
  return std::get<drawn_shape> (stroke.fields.at ("shape"));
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
source_shape (const operation_record &stroke, pixel_rect domain)
{
  auto shape = stroke.get<drawn_shape> ("shape");
  _turn (shape, domain, stroke.get ("angle"));
  move_shape (shape, stroke.get ("source_x"), stroke.get ("source_y"));
  return shape;
}

std::optional<retouch_hit>
hit_stroke (const operation_values &values, int layer, pixel_rect domain,
            mask_point p)
{
  const auto &strokes = retouch_strokes (values);
  for (const auto part : { retouch_part::shape, retouch_part::source })
    for (std::size_t i = strokes.size (); i-- > 0;)
      {
        const auto &s = strokes[i];
        if (s.get<std::int32_t> ("layer") != layer
            || (part == retouch_part::source && !copies (s)))
          continue;
        if (shape_covers (part == retouch_part::shape
                              ? s.get<drawn_shape> ("shape")
                              : source_shape (s, domain),
                          domain, p))
          return retouch_hit{ i, part };
      }
  return {};
}

retouch_gesture::retouch_gesture (operation_values values, pixel_rect domain,
                                  const retouch_template &next, mask_point at)
    : base (std::move (values)), domain (domain), origin (at),
      grabbed{ retouch_strokes (base).size (), retouch_part::shape },
      drawing (next)
{
}

retouch_gesture::retouch_gesture (operation_values values, pixel_rect domain,
                                  retouch_hit grabbed, mask_point at,
                                  retouch_motion motion)
    : base (std::move (values)), domain (domain), origin (at),
      grabbed (grabbed), motion (motion)
{
}

std::optional<operation_values>
retouch_gesture::update (mask_point p, float pressure)
{
  auto result = base;
  auto &strokes = retouch_strokes (result);
  if (!drawing)
    {
      auto &s = strokes.at (grabbed.index);
      if (motion != retouch_motion::move)
        {
          const bool source = grabbed.part == retouch_part::source;
          const auto center = shape_center (
              source ? source_shape (s, domain) : _shape (s), domain);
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
            s.fields.at ("angle")
                = _angle (s.get ("angle") + (source ? angle : -angle));
          return result;
        }
      const float dx = p.x - origin.x, dy = p.y - origin.y;
      if (grabbed.part == retouch_part::shape)
        move_shape (_shape (s), dx, dy);
      else
        for (const auto &[key, d] :
             { std::pair ("source_x", dx), std::pair ("source_y", dy) })
          s.fields.at (key) = std::clamp (s.get (key) + d, -1.f, 1.f);
      return result;
    }

  const auto &t = *drawing;
  const float side = std::min (domain.width, domain.height);
  const float dx = std::abs (p.x - origin.x) * domain.width / side,
              dy = std::abs (p.y - origin.y) * domain.height / side;
  auto s = t.values;
  auto &shape = _shape (s);
  // a click uses the size of the template, a drag draws the size
  const float sample = 1 / side;
  if (t.kind == retouch_drawing::circle)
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
      const bool path = t.kind == retouch_drawing::path;
      const mask_knot knot
          = path ? mask_knot{ p, t.border, 0, 1 }
                 : mask_knot{ p, t.radius * std::clamp (pressure, .01f, 1.f),
                              t.hardness, 1 };
      if (line.knots.empty () || line.knots.back ().point != knot.point)
        line.knots.push_back (knot);
      line.closed = path;
      shape = line;
      if (!valid_shape (shape))
        return {};
    }

  if (copies (s))
    {
      // beside the shape at first, on the side with more room
      const auto area = shape_area (shape, domain).value_or (domain);
      const float beside = 1.5f * area.width / domain.width;
      const auto offset = t.source.value_or (mask_point{
          shape_center (shape, domain).x < .5f ? beside : -beside, 0 });
      s.fields.at ("source_x") = std::clamp (offset.x, -1.f, 1.f);
      s.fields.at ("source_y") = std::clamp (offset.y, -1.f, 1.f);
    }
  strokes.push_back (std::move (s));
  return result;
}

void
resize_stroke (operation_record &stroke, pixel_rect domain, float factor)
{
  auto &shape = _shape (stroke);
  // stop where a shape covers the image or little more than a sample
  const auto area = shape_area (shape, domain);
  if (!area
      || (factor > 1 ? *area == domain : area->width * area->height <= 4))
    return;
  scale_shape (shape, domain, factor);
}

void
soften_stroke (operation_record &stroke, float factor)
{
  constexpr float least = .0005f, most = 1;
  auto &shape = _shape (stroke);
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
turn_stroke (operation_record &stroke, pixel_rect domain, float angle)
{
  _turn (_shape (stroke), domain, angle);
}
}
