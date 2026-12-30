/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/masks/draw.h"
#include "kernels/mask_ellipse.h"
#include "kernels/mask_gradient.h"
#include "kernels/mask_stroke.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace dt
{
image_buffer
draw_shape (device_chain &chain, const drawn_shape &shape, pixel_rect domain,
            pixel_rect window, sample_grid grid)
{
  const float side = std::min (domain.width, domain.height);
  const auto pixel = [&] (mask_point p)
    {
      return mask_point{ domain.x + p.x * domain.width - .5f,
                         domain.y + p.y * domain.height - .5f };
    };
  const auto draw = [&] (const auto &kernel, const auto &...args)
    {
      return invoke_image (chain, window,
                           { color_model::none, channel_role::coverage }, grid,
                           kernel, args...);
    };
  if (const auto *e = std::get_if<ellipse> (&shape))
    {
      const auto p = pixel (e->center);
      const float a = side * e->rx, b = side * e->ry;
      const float outer_a = a + e->border * (e->proportional ? a : side);
      const float outer_b = b + e->border * (e->proportional ? b : side);
      return draw (kernels::mask_ellipse, p.x, p.y, a, b, outer_a, outer_b,
                   std::cos (e->angle), std::sin (e->angle));
    }
  if (const auto *g = std::get_if<gradient> (&shape))
    {
      const auto p = pixel (g->center);
      return draw (kernels::mask_gradient, p.x, p.y, std::cos (g->angle),
                   std::sin (g->angle), g->width * side, g->curvature / side,
                   int (g->sigmoid));
    }
  const auto &s = std::get<stroke> (shape);
  const auto vertices = stroke_outline (s, domain);
  static_assert (sizeof (stroke_vertex) == 5 * sizeof (float));
  auto points = std::make_shared<Halide::Runtime::Buffer<float>> (
      5, int (vertices.size ()));
  std::memcpy (points->data (), vertices.data (),
               vertices.size () * sizeof (stroke_vertex));
  return draw (kernels::mask_stroke, points, int (s.closed),
               int (s.linear_falloff));
}
}
