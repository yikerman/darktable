/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/masks/brush.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <source_location>
#include <tuple>

using namespace dt;
using namespace dt::masks;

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
  constexpr mask_point origin{ 0, 0 };
  brush pen;
  _check (pen.sample (origin, .125f) == mask_knot{ origin, .05f, .66f, 1 });
  _check (pen.smoothing == brush_smoothing::medium);
  pen.radius = 1;
  _check (pen.sample (origin, 1).radius == .5f);
  pen.radius = .125;
  pen.hardness = .5;
  using enum pressure_mode;
  const auto check_pressure
      = [&] (pressure_mode mode, mask_knot quarter, mask_knot minimum)
    {
      pen.pressure = mode;
      _check (pen.sample (origin, .25f) == quarter);
      _check (pen.sample (origin, 0) == minimum);
      const stroke dot{ { quarter } };
      _check (pen.finish (dot) == dot && valid_shape (dot));
    };
  const mask_knot unchanged{ origin, .125f, .5f, 1 };
  check_pressure (off, unchanged, unchanged);
  check_pressure (hardness_relative, { origin, .125f, .125f, 1 },
                  { origin, .125f, .0005f, 1 });
  check_pressure (hardness_absolute, { origin, .125f, .25f, 1 },
                  { origin, .125f, .0005f, 1 });
  for (const auto mode : { opacity_relative, opacity_absolute })
    check_pressure (mode, { origin, .125f, .5f, .25f },
                    { origin, .125f, .5f, .05f });
  check_pressure (size_relative, { origin, .03125f, .5f, 1 },
                  { origin, .00005f, .5f, 1 });

  // radius 1/8 gives maximum deviations of .00625, .0125 and .025
  const auto curve = [] (float height)
    {
      return stroke{ { { { 0, 0 }, .125f },
                       { { .5f, height }, .125f },
                       { { 1, 0 }, .125f } } };
    };
  for (auto [level, small, large] :
       { std::tuple{ brush_smoothing::low, 3, 3 },
         std::tuple{ brush_smoothing::medium, 2, 3 },
         std::tuple{ brush_smoothing::high, 2, 2 } })
    {
      pen.smoothing = level;
      _check (pen.finish (curve (.01f)).knots.size () == std::size_t (small));
      _check (pen.finish (curve (.02f)).knots.size () == std::size_t (large));
      _check (pen.finish (curve (0)).knots.size () == 2);
    }

  // geometry alone cannot distinguish these straight lines
  pen.smoothing = brush_smoothing::medium;
  for (const auto mode :
       { size_relative, hardness_relative, opacity_absolute })
    {
      pen.pressure = mode;
      stroke line{ { pen.sample (origin, .25f), pen.sample ({ .5f, 0 }, .5f),
                     pen.sample ({ 1, 0 }, .75f) } };
      _check (pen.finish (line).knots.size () == 2);
      line.knots[1] = pen.sample ({ .5f, 0 }, 1);
      _check (pen.finish (line).knots.size () == 3);
    }
  for (const auto mode : { hardness_absolute, opacity_relative })
    {
      pen.pressure = mode;
      stroke line{ { pen.sample (origin, .5f), pen.sample ({ .5f, 0 }, .6f),
                     pen.sample ({ 1, 0 }, .5f) } };
      _check (pen.finish (line).knots.size () == 2);
      line.knots[1] = pen.sample ({ .5f, 0 }, .65f);
      _check (pen.finish (line).knots.size () == 3);
    }
  // a loop has a zero-length chord. a cubic through its turning point
  // must start and end tangent to the first and last segments
  auto loop = curve (.375f);
  loop.knots[2].point = origin;
  const auto fitted = pen.finish (loop);
  _check (fitted.knots.size () == 3);
  _check (fitted.knots.front ().out->y == .125f
          && fitted.knots.back ().in->y == .125f);
  const auto turn = pen.finish (curve (.375f));
  _check (turn.knots[1].out->y == .375f
          && std::abs (turn.knots[1].in->x - 1.f / 3) < 1e-6f);
  loop.closed = true;
  smooth (loop, 0);
  _check (loop.knots.front ().out->y == .0625f);
}
