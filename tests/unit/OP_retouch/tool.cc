/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/retouch/tool.h"
#include "ops/retouch/settings.h"
#include "session/edit_session.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <numbers>
#include <source_location>

using namespace dt;
using namespace dt::ops;
using where = std::source_location;

static void
_check (bool good, where at = where::current ())
{
  if (good)
    return;
  std::fprintf (stderr, "line %u failed\n", at.line ());
  std::abort ();
}

static bool
_near (double a, double b, double tolerance = 1e-5)
{
  return std::abs (a - b) <= tolerance;
}

int
main ()
{
  const pixel_rect domain{ 10, 20, 200, 100 };
  const instance_id id{ 1 };
  edit image{};
  image.stack = { { id, defaults ("retouch") } };
  edit_session session (image);
  const auto values = [&] (const edit &e) -> const operation_values &
    { return std::get<operation_values> (e.stack[0].params); };
  const auto change = [&] (const operation_values &v)
    {
      auto next = *session.accepted ();
      next.stack[0].params = v;
      _check (valid_operation (v));
      return next;
    };

  // start a clone circle, cancel, then draw a healing path
  retouch_template next;
  next.values.fields.at ("algorithm") = std::int32_t (repair::clone);
  {
    const auto token = session.begin (id);
    retouch_gesture draw (values (*session.accepted ()), domain, next,
                          { .25f, .5f });
    session.update (*token, change (*draw.update ({ .3f, .5f })));
    _check (retouch_strokes (values (*session.current ())).size () == 1);
    session.cancel (*token);
  }
  _check (retouch_strokes (values (*session.current ())).empty ()
          && session.revisions ().size () == 1);
  next.kind = retouch_drawing::path;
  next.values.fields.at ("algorithm") = std::int32_t (repair::heal);
  next.values.fields.at ("layer") = 2;
  {
    const auto token = session.begin (id);
    retouch_gesture draw (values (*session.accepted ()), domain, next,
                          { .2f, .4f });
    _check (!draw.update ({ .2f, .4f }) && !draw.update ({ .3f, .4f }));
    session.update (*token, change (*draw.update ({ .3f, .6f })));
    session.update (*token, change (*draw.update ({ .2f, .6f })));
    session.finish (*token);
  }
  _check (session.revisions ().size () == 2);
  auto v = values (*session.current ());
  {
    const auto &strokes = retouch_strokes (v);
    _check (strokes.size () == 1
            && strokes[0].get<std::int32_t> ("algorithm") == int (repair::heal)
            && strokes[0].get<std::int32_t> ("layer") == 2);
    const auto &path
        = std::get<stroke> (strokes[0].get<drawn_shape> ("shape"));
    _check (path.closed && path.knots.size () == 4);
  }

  // only shapes of the displayed scale react. the source lies beside the shape
  _check (!hit_stroke (v, 0, domain, { .25f, .5f }));
  _check (hit_stroke (v, 2, domain, { .25f, .5f })
          == retouch_hit{ 0, retouch_part::shape });
  const float dx = retouch_strokes (v)[0].get ("source_x");
  _check (dx > .1f
          && hit_stroke (v, 2, domain, { .25f + dx, .5f })
                 == retouch_hit{ 0, retouch_part::source });
  _check (!hit_stroke (v, 2, domain, { .9f, .9f }));

  // moving the shape takes the source along. moving the source leaves the
  // shape
  auto moved
      = *retouch_gesture (v, domain, { 0, retouch_part::shape }, { .25f, .5f })
             .update ({ .35f, .45f });
  _check (hit_stroke (moved, 2, domain, { .35f, .45f })
              == retouch_hit{ 0, retouch_part::shape }
          && retouch_strokes (moved)[0].get ("source_x") == dx);
  moved
      = *retouch_gesture (v, domain, { 0, retouch_part::source }, { .4f, .5f })
             .update ({ .6f, .3f });
  _check (retouch_strokes (moved)[0].get<drawn_shape> ("shape")
          == retouch_strokes (v)[0].get<drawn_shape> ("shape"));
  _check (_near (retouch_strokes (moved)[0].get ("source_x"), dx + .2f)
          && _near (retouch_strokes (moved)[0].get ("source_y"), -.2f));
  moved
      = *retouch_gesture (v, domain, { 0, retouch_part::source }, { .4f, .5f })
             .update ({ 9, .5f });
  _check (valid_operation (moved));

  // a click takes the size of the template, a drag draws a round circle
  next = {};
  next.radius = .1f;
  next.source = mask_point{ -.3f, .1f };
  v = *retouch_gesture (v, domain, next, { .5f, .5f }).update ({ .5f, .5f });
  auto s = retouch_strokes (v)[1];
  _check (std::get<ellipse> (s.get<drawn_shape> ("shape")).rx == .1f
          && s.get ("source_x") == -.3f && s.get ("source_y") == .1f);
  const auto wide
      = *retouch_gesture (v, domain, next, { .5f, .5f }).update ({ .6f, .5f });
  _check (_near (
      std::get<ellipse> (retouch_strokes (wide)[2].get<drawn_shape> ("shape"))
          .ry,
      .2f));
  next.kind = retouch_drawing::brush;
  const auto brushed = *retouch_gesture (v, domain, next, { .5f, .5f })
                            .update ({ .5f, .5f }, .5f);
  _check (_near (std::get<stroke> (
                     retouch_strokes (brushed)[2].get<drawn_shape> ("shape"))
                     .knots.at (0)
                     .radius,
                 .05f));

  // a turned source is where the operation reads. (x, y) goes to c + d + R (x,
  // y)
  s = retouch_strokes (brushed)[2];
  s.fields.at ("shape") = drawn_shape (
      stroke{ { { { .4f, .5f }, .01f }, { { .6f, .5f }, .01f } } });
  s.fields.at ("source_x") = .1f;
  s.fields.at ("source_y") = 0.f;
  s.fields.at ("angle") = std::numbers::pi_v<float> / 6;
  const auto line = std::get<stroke> (source_shape (s, domain));
  _check (_near (line.knots[1].point.x,
                 .6f + .1f * std::cos (std::numbers::pi / 6))
          && _near (line.knots[1].point.y,
                    .5f + .1f * 2 * std::sin (std::numbers::pi / 6)));
  const auto placed = place (retouch_stroke (s), domain);
  const pixel_rect tip{ int (domain.x + .6 * domain.width),
                        int (domain.y + .5 * domain.height), 1, 1 };
  const auto read = placed->source (tip, domain);
  const auto end = line.knots[1].point;
  _check (contains (read, { int (domain.x + end.x * domain.width),
                            int (domain.y + end.y * domain.height), 1, 1 }));

  // a quarter turn of the pointer around the center. a turned shape keeps its
  // source
  auto base = brushed;
  retouch_strokes (base) = { s };
  const auto turned = [&] (retouch_part part, retouch_motion motion)
    {
      const float shift = part == retouch_part::source ? .1f : 0;
      retouch_gesture turn (base, domain, { 0, part }, { .6f + shift, .5f },
                            motion);
      turn.update ({ .55f + shift, .6f });
      return retouch_strokes (*turn.update ({ .5f + shift, .7f }))[0];
    };
  const auto tip_of = [&] (const drawn_shape &shape)
    { return std::get<stroke> (shape).knots[1].point; };
  const auto near = [] (mask_point a, mask_point b)
    { return _near (a.x, b.x) && _near (a.y, b.y); };
  auto t = turned (retouch_part::shape, retouch_motion::turn);
  _check (near (tip_of (t.get<drawn_shape> ("shape")), { .5f, .7f })
          && near (tip_of (source_shape (t, domain)), end));
  t = turned (retouch_part::shape, retouch_motion::turn_both);
  _check (near (tip_of (t.get<drawn_shape> ("shape")), { .5f, .7f })
          && t.get ("angle") == s.get ("angle"));
  t = turned (retouch_part::source, retouch_motion::turn);
  _check (t.get<drawn_shape> ("shape") == s.get<drawn_shape> ("shape")
          && _near (t.get ("angle"), std::numbers::pi * (1. / 6 + .5)));

  // adjustments keep the center and stay valid however often they repeat
  for (auto r : retouch_strokes (brushed))
    for (const float factor : { 1.3f, 1 / 1.3f })
      {
        const auto center
            = shape_center (r.get<drawn_shape> ("shape"), domain);
        for (int i = 0; i < 100; ++i)
          {
            resize_stroke (r, domain, factor);
            soften_stroke (r, factor);
            turn_stroke (r, domain, .1f);
          }
        const auto &shape = r.get<drawn_shape> ("shape");
        const auto after = shape_center (shape, domain);
        _check (valid_shape (shape) && _near (after.x, center.x, 1e-3)
                && _near (after.y, center.y, 1e-3));
      }
}
