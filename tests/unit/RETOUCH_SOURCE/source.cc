/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/retouch/tool.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <numbers>
#include <source_location>

using namespace dt;
using namespace dt::ops;

static void
_check (bool ok, std::source_location where = std::source_location::current ())
{
  if (!ok)
    {
      std::fprintf (stderr, "failed at line %u\n", where.line ());
      std::abort ();
    }
}

int
main ()
{
  constexpr pixel_rect frame{ -21, 53, 1616, 1080 };
  constexpr mask_point start{ .2f, .54f }, end{ .8f, .54f };
  using enum retouch_drawing;
  for (const auto algorithm : { repair::clone, repair::heal })
    {
      retouch_template next{ .kind = brush,
                             .values = { .algorithm = algorithm } };
      next.tip.pressure = masks::pressure_mode::opacity_absolute;
      retouch_gesture draw ({}, frame, next, start);
      const auto pressed = draw.update (start, .25f);
      const auto held = draw.update (end);
      const auto released = draw.update (end, 0, true);
      for (const auto *state : { &pressed, &held, &released })
        {
          const auto &s = state->value ().strokes.at (0);
          _check (s.source == mask_point{ .01f, .01f });
          const auto samples = place (s, frame);
          _check (samples && samples->dx == 16 && samples->dy == 11);
          const auto source = std::get<stroke> (source_shape (s, frame));
          _check (source.linear_falloff
                  && source.knots.front ().density == .25f);
          for (const auto &k : std::get<stroke> (s.shape).knots)
            {
              const pixel_rect tip{ frame.x + int (k.point.x * frame.width),
                                    frame.y + int (k.point.y * frame.height),
                                    1, 1 };
              _check (contains (samples->area, tip));
              _check (samples->source (tip, frame)
                      == pixel_rect{ tip.x + 16, tip.y + 11, 1, 1 });
            }
        }

      next.kind = path;
      retouch_gesture outline ({}, frame, next, start);
      _check (!outline.update (start) && !outline.update (end));
      const auto area = outline.update ({ .47f, .8f });
      const auto &polygon = area->strokes.front ();
      _check (polygon.source == mask_point{ .02f, .02f });
      for (const auto &k : std::get<stroke> (polygon.shape).knots)
        _check (k.radius == .05f);

      for (const auto kind : { circle, retouch_drawing::ellipse })
        {
          next.kind = kind;
          const float minor = kind == circle ? .02f : .01414f;
          retouch_gesture spot ({}, frame, next, start);
          const auto click = spot.update (start)->strokes.front ();
          const auto &shape = std::get<dt::ellipse> (click.shape);
          _check (shape.center == start && shape.rx == .02f
                  && shape.ry == minor && shape.border == .02f
                  && !shape.proportional);
          _check (shape.angle
                  == (kind == circle ? 0 : std::numbers::pi_v<float> / 2));
          _check (click.source == mask_point{ .02f, -minor });
          const auto drag = spot.update (end)->strokes.front ();
          _check (drag.shape == click.shape
                  && drag.source == mask_point{ end.x - start.x, 0 });
          _check (spot.update (start)->strokes.front ().source
                  == mask_point{});
          const mask_point edge{ .995f, .5f };
          const auto partial
              = retouch_gesture ({}, frame, next, edge).update (edge);
          const auto &s = partial->strokes.front ();
          _check (s.source == click.source && edge.x + s.source.x > 1);
          const auto sampled = place (s, frame);
          _check (sampled
                  && sampled->area.x + sampled->area.width
                         == frame.x + frame.width - sampled->dx);
        }
    }
  for (bool fixed : { false, true })
    {
      const mask_point pick{ .75f, .28f };
      retouch_template next{ .kind = circle,
                             .source = retouch_pick{ pick, fixed } };
      retouch_gesture draw ({}, frame, next, start);
      const auto delta = draw.update (start)->strokes.front ().source;
      _check (delta == mask_point{ pick.x - start.x, pick.y - start.y });
      draw.update (end);
      draw.remember_source (next);
      next.kind = brush;
      const auto repeat = retouch_gesture ({}, frame, next, end).update (end);
      const auto &s = repeat->strokes.front ();
      _check (
          s.source
          == (fixed ? mask_point{ pick.x - end.x, pick.y - end.y } : delta));
      _check (place (s, frame).has_value () == fixed);
    }
}
