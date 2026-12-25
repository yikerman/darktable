/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/liquify.h"
#include "runtime/operation.h"

#include <cmath>

// a curved change of frame that uses only what any operation declares. its two
// shears have an exact inverse, although no straight line stays straight
namespace dt::ops
{
extern const operation_spec crop_spec;
extern operation_kernel crop;

static frame_change
_bend (const operation_values &v, const operation_frame &input)
{
  const auto in = input.bounds;
  const double depth = v.get ("depth") * input.scale,
               rate = v.get ("rate") / input.scale;
  const int margin = int (std::ceil (depth));
  return { .bounds = { 0, 0, in.width + 2 * margin, in.height + 2 * margin },
           .forward = [=] (point_in<space::input> p) -> point_in<space::output>
             {
               const double x = p.x - in.x + margin
                                + depth * std::sin (rate * (p.y - in.y));
               return { x, p.y - in.y + margin + depth * std::sin (rate * x) };
             },
           .reverse = [=] (point_in<space::output> p) -> point_in<space::input>
             {
               const double y = p.y - margin - depth * std::sin (rate * p.x);
               return { p.x - margin - depth * std::sin (rate * y) + in.x,
                        y + in.y };
             } };
}

static input_area
_needs (const operation_values &v, const operation_frame &input,
        output_area window)
{
  return source_area (_bend (v, input), input.bounds, window, 1);
}

extern const operation_spec bend_spec{ .name = "bend",
                                       .label = "bend",
                                       .model = color_model::rgb,
                                       .fields
                                       = { { "depth", "depth", 2.5f, 0, 100 },
                                           { "rate", "rate", .3f, 0, 1 } },
                                       .needs = _needs,
                                       .geometry = _bend };

image_buffer
bend (device_chain &chain, const image_buffer &input,
      const operation_context &context)
{
  const auto change = _bend (context.params, context.frame);
  const auto r = context.window;
  auto map = std::make_shared<Halide::Runtime::Buffer<float>> (
      Halide::Runtime::Buffer<float>::make_interleaved (r.width, r.height, 2));
  map->set_min (r.x, r.y, 0);
  for (int y = r.y; y < r.y + r.height; ++y)
    for (int x = r.x; x < r.x + r.width; ++x)
      {
        const auto p = change.reverse ({ double (x), double (y) });
        (*map) (x, y, 0) = float (p.x - x);
        (*map) (x, y, 1) = float (p.y - y);
      }
  auto out = chain.allocate (r, input.format (), { context.frame.scale });
  chain.submit (kernels::liquify, input, map, 1, 0, out);
  return out;
}
}

namespace dt
{
std::span<const operation_spec *const>
operations ()
{
  static const operation_spec *const entries[]{ &ops::crop_spec,
                                                &ops::bend_spec };
  return entries;
}

operation_kernel &
kernel_for (std::string_view name)
{
  return name == "crop" ? ops::crop : ops::bend;
}
}
