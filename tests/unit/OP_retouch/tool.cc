/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/retouch/tool.h"
#include "ops/retouch/settings.h"
#include "session/edit_session.h"
#include "tests/unit/support/edits.h"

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
  edit_session session (cases::valid (image));
  const auto values = [&] (const edit &e)
    { return e.stack[0].params.as<retouch_settings> (); };
  const auto change = [&] (const retouch_settings &v)
    {
      auto next = *session.accepted ();
      next.stack[0].params = v;
      _check (valid_operation (v));
      return cases::valid (next);
    };

  // start a clone circle, cancel, then draw a healing path
  retouch_template next;
  next.values.algorithm = repair::clone;
  {
    const auto token = session.begin (id);
    retouch_gesture draw (values (*session.accepted ()), domain, next,
                          { .25f, .5f });
    session.update (*token, change (*draw.update ({ .3f, .5f })));
    _check (values (*session.current ()).strokes.size () == 1);
    session.cancel (*token);
  }
  _check (values (*session.current ()).strokes.empty ()
          && session.revisions ().size () == 1);
  next.kind = retouch_drawing::path;
  next.values.algorithm = repair::heal;
  next.values.layer = 2;
  next.source = mask_point{ .25f, 0 };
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
    const auto &strokes = v.strokes;
    _check (strokes.size () == 1 && strokes[0].algorithm == repair::heal
            && strokes[0].layer == 2);
    const auto &path = std::get<stroke> (strokes[0].shape);
    _check (path.closed && !path.linear_falloff && path.knots.size () == 4);
  }

  // only shapes of the displayed scale react. the source lies beside the shape
  _check (!hit_stroke (v, 0, domain, { .25f, .5f }));
  _check (hit_stroke (v, 2, domain, { .25f, .5f })
          == retouch_hit{ 0, retouch_part::shape });
  const float dx = v.strokes[0].source.x;
  _check (dx == .25f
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
          && moved.strokes[0].source.x == dx);
  moved
      = *retouch_gesture (v, domain, { 0, retouch_part::source }, { .4f, .5f })
             .update ({ .6f, .3f });
  _check (moved.strokes[0].shape == v.strokes[0].shape);
  _check (_near (moved.strokes[0].source.x, dx + .2f)
          && _near (moved.strokes[0].source.y, -.2f));
  moved
      = *retouch_gesture (v, domain, { 0, retouch_part::source }, { .4f, .5f })
             .update ({ 9, .5f });
  _check (valid_operation (moved));

  // a drag changes the source without changing the size
  next = {};
  next.radius = .1f;
  next.source = mask_point{ -.3f, .1f };
  v = *retouch_gesture (v, domain, next, { .5f, .5f }).update ({ .5f, .5f });
  auto s = v.strokes[1];
  _check (std::get<ellipse> (s.shape).rx == .1f && s.source.x == -.3f
          && s.source.y == .1f);
  const auto dragged
      = *retouch_gesture (v, domain, next, { .5f, .5f }).update ({ .6f, .5f });
  _check (dragged.strokes[2].shape == s.shape
          && _near (dragged.strokes[2].source.x, .1f)
          && dragged.strokes[2].source.y == 0);
  next.kind = retouch_drawing::brush;
  retouch_gesture brush (v, domain, next, { .5f, .5f });
  const auto pressed = brush.update ({ .5f, .5f }, .125f);
  const auto brushed = *brush.update ({ .6f, .6f }, 0, true);
  _check (pressed->strokes == brushed.strokes);
  const auto &dot = std::get<stroke> (brushed.strokes[2].shape);
  _check (dot.linear_falloff && dot.knots.size () == 1
          && dot.knots.front () == mask_knot{ { .5f, .5f }, .05f, .66f, 1 });
  next.tip.pressure = masks::pressure_mode::size_relative;
  retouch_gesture drag (v, domain, next, { .5f, .5f });
  drag.update ({ .5f, .5f }, .25f);
  drag.update ({ .6f, .5f }, .5f);
  next.tip.adjust (false, true);
  next.values.opacity = .75f;
  const auto preview = drag.adjust_brush (next);
  const auto release = drag.update ({ .6f, .5f }, 0, true);
  const auto &taper = std::get<stroke> (release->strokes[2].shape);
  const auto &held = std::get<stroke> (preview->strokes[2].shape);
  _check (release->strokes[2].opacity == .75f && held.linear_falloff
          && taper.linear_falloff
          && held.knots.back ().radius == taper.knots.back ().radius);
  _check (taper.knots.size () == 2 && taper.knots.front ().radius == .0125f
          && _near (taper.knots.back ().radius, .025 / .97));

  // a turned source is where the operation reads. (x, y) goes to c + d + R (x,
  // y)
  s = brushed.strokes[2];
  s.shape = stroke{ { { { .4f, .5f }, .01f }, { { .6f, .5f }, .01f } } };
  s.source = { .1f, 0 };
  s.angle = std::numbers::pi_v<float> / 6;
  const auto line = std::get<stroke> (source_shape (s, domain));
  _check (_near (line.knots[1].point.x,
                 .6f + .1f * std::cos (std::numbers::pi / 6))
          && _near (line.knots[1].point.y,
                    .5f + .1f * 2 * std::sin (std::numbers::pi / 6)));
  const auto placed = place (s, domain);
  const pixel_rect tip{ int (domain.x + .6 * domain.width),
                        int (domain.y + .5 * domain.height), 1, 1 };
  const auto read = placed->source (tip, domain);
  const auto end = line.knots[1].point;
  _check (contains (read, { int (domain.x + end.x * domain.width),
                            int (domain.y + end.y * domain.height), 1, 1 }));

  // a quarter turn of the pointer around the center. a turned shape keeps its
  // source
  auto base = brushed;
  base.strokes = { s };
  const auto turned = [&] (retouch_part part, retouch_motion motion)
    {
      const float shift = part == retouch_part::source ? .1f : 0;
      retouch_gesture turn (base, domain, { 0, part }, { .6f + shift, .5f },
                            motion);
      turn.update ({ .55f + shift, .6f });
      return turn.update ({ .5f + shift, .7f })->strokes[0];
    };
  const auto tip_of = [&] (const drawn_shape &shape)
    { return std::get<stroke> (shape).knots[1].point; };
  const auto near = [] (mask_point a, mask_point b)
    { return _near (a.x, b.x) && _near (a.y, b.y); };
  auto t = turned (retouch_part::shape, retouch_motion::turn);
  _check (near (tip_of (t.shape), { .5f, .7f })
          && near (tip_of (source_shape (t, domain)), end));
  t = turned (retouch_part::shape, retouch_motion::turn_both);
  _check (near (tip_of (t.shape), { .5f, .7f }) && t.angle == s.angle);
  t = turned (retouch_part::source, retouch_motion::turn);
  _check (t.shape == s.shape
          && _near (t.angle, std::numbers::pi * (1. / 6 + .5)));

  // adjustments keep the center and stay valid however often they repeat
  for (auto r : brushed.strokes)
    for (const float factor : { 1.3f, 1 / 1.3f })
      {
        const auto center = shape_center (r.shape, domain);
        for (int i = 0; i < 100; ++i)
          {
            resize_stroke (r, domain, factor);
            soften_stroke (r, factor);
            turn_stroke (r, domain, .1f);
          }
        const auto &shape = r.shape;
        const auto after = shape_center (shape, domain);
        _check (valid_shape (shape) && _near (after.x, center.x, 1e-3)
                && _near (after.y, center.y, 1e-3));
      }
}
