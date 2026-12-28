/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/operation_definition.hpp"
#include "kernels/liquify.h"
#include "ops/crop/settings.h"
#include "ops/exposure/settings.h"
#include "runtime/operation.h"

#include <cmath>

// a curved change of frame that uses only what any operation declares. its two
// shears have an exact inverse, although no straight line stays straight
namespace dt::ops
{
extern const operation_spec crop_spec, exposure_spec;
image_buffer crop (device_chain &, const image_buffer &, const crop_settings &,
                   const operation_context &);
image_buffer exposure (device_chain &, const image_buffer &,
                       const exposure_settings &, const operation_context &);

struct bend_settings
{
  static constexpr auto name = "bend";
  float depth = 2.5f, rate = .3f;
};

static frame_change
_bend (const bend_settings &b, const operation_frame &input)
{
  const auto in = input.bounds;
  const double depth = b.depth * input.scale, rate = b.rate / input.scale;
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
_needs (const bend_settings &b, const operation_frame &input,
        output_area window)
{
  return source_area (_bend (b, input), input.bounds, window, 1);
}

using s = bend_settings;
extern const operation_spec bend_spec
    = operation_definition<s>{ .label = "bend",
                               .model = color_model::rgb,
                               .fields
                               = { { "depth", &s::depth, "depth", 0, 100 },
                                   { "rate", &s::rate, "rate" } },
                               .needs = _needs,
                               .geometry = _bend,
                               .order = 1 };

image_buffer
bend (device_chain &chain, const image_buffer &input, const bend_settings &b,
      const operation_context &context)
{
  const auto change = _bend (b, context.frame);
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
                                                &ops::exposure_spec,
                                                &ops::bend_spec };
  return entries;
}

operation_kernel &
kernel_for (std::string_view name)
{
  return name == "crop"       ? erased_kernel<ops::crop>::run
         : name == "exposure" ? erased_kernel<ops::exposure>::run
                              : erased_kernel<ops::bend>::run;
}

operation_report *
report_for (std::string_view)
{
  return nullptr;
}

operation_resolver *
resolver_for (std::string_view)
{
  return nullptr;
}
}
