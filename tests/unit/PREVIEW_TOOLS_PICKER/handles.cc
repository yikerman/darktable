/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/COLOR_BOUNDARY/check.h"
#include "ui/gui/color_picker_proxy.hpp"

using namespace dt;
using cases::check;
using cases::close;

int
main ()
{
  constexpr pixel_point size{ 512, 256 };
  const sample_box prior{ { .75, .25 }, { .25, .75 } };
  for (double x : { .25, .75 })
    for (double y : { .25, .75 })
      {
        // 568e41788a src/views/darkroom.c:4484-4500 measures each axis
        // independently. the six logical pixel limit is exclusive
        const pixel_point hit{ x + 5 / size.x, y - 5 / size.y };
        const sample_drag resize (&prior, hit, size, 0.);
        const auto native = resize.box (hit);
        check (native.start == hit && native.end == hit);
        const auto unchanged = sample_drag (&prior, hit, size, .5).box (hit);
        check (unchanged.start == prior.start && unchanged.end == prior.end);
        const auto smaller = resize.box ({ .5, .5 });
        check (smaller.start
               == pixel_point{ x == .25 ? .5 : .25, y == .25 ? .5 : .25 });
        check (smaller.end
               == pixel_point{ x == .25 ? .75 : .5, y == .25 ? .75 : .5 });
        const pixel_point edge{ x + 6 / size.x, y };
        const auto fresh = sample_drag (&prior, edge, size, .5).box (edge);
        close (fresh.start.x, edge.x - .02, 1e-10);
        close (fresh.end.y, edge.y + .04, 1e-10);
      }
  const sample_drag preview (nullptr, { .5, .5 }, size, .5);
  const auto click = preview.box ({ .5, .5 });
  close (click.start.x, .48, 1e-10);
  close (click.end.y, .54, 1e-10);
  const auto clipped = preview.box ({ 0, 1 });
  check (clipped.start == pixel_point{ 0, .5 - .5 / size.y });
  check (clipped.end == pixel_point{ .5 + .5 / size.x, 1 });
}
