/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "process.h"
#include "kernels/toneequal.h"
#include "kernels/toneequal_eigf.h"
#include "kernels/toneequal_eigf_quantized.h"
#include "kernels/toneequal_guided.h"
#include "kernels/toneequal_histogram.h"
#include "kernels/toneequal_mask.h"
#include "kernels/toneequal_spot.h"
#include "runtime/gaussian.h"

#include <algorithm>
#include <cmath>

namespace dt::ops
{
image_buffer
toneequal_guide (device_chain &chain, const image_buffer &input,
                 const toneequal_settings &p, const operation_context &context)
{
  const bool filter = p.details != toneequal_filter::none;
  const auto bounds = input.bounds ();
  if (filter && bounds != pixel_rect (context.frame.bounds))
    throw std::invalid_argument (
        "tone equalizer filtering requires the whole frame");
  const bool boost = filter && !p.averaged ();
  constexpr sample_format plane{ color_model::none, channel_role::coverage };
  auto current = chain.allocate (bounds, plane, input.grid ());
  chain.submit (kernels::toneequal_mask, input, int (p.method),
                std::exp2 (p.exposure_boost), boost ? .0625f : 0.f,
                boost ? std::exp2 (p.contrast_boost) : 1.f, current);
  if (!filter)
    return current;
  const toneequal_grid g (p, bounds.width, bounds.height);
  const float regularization = 1.f / p.feathering;
  if (p.guided ())
    {
      const auto base = current;
      for (int i = 0; i < p.iterations; ++i)
        {
          const bool last = i + 1 == p.iterations;
          auto next
              = last ? chain.allocate (bounds, plane, input.grid ())
                     : chain.allocate ({ 0, 0, g.width, g.height }, plane);
          chain.submit (kernels::toneequal_guided, current,
                        last ? base : current, g.width, g.height,
                        int (g.radius), regularization, p.quantization,
                        int (last && p.averaged ()), next);
          current = std::move (next);
        }
    }
  else
    {
      const auto &kernel = p.quantization != 0
                               ? kernels::toneequal_eigf_quantized
                               : kernels::toneequal_eigf;
      const auto k = gaussian_coefficients (g.radius);
      auto next = chain.allocate (bounds, plane, input.grid ());
      for (int i = 0; i < p.iterations; ++i)
        {
          chain.reuse (next);
          chain.submit (kernel, current, g.width, g.height, regularization,
                        p.quantization,
                        int (i + 1 == p.iterations && p.averaged ()), k[0],
                        k[1], k[2], k[3], k[4], k[5], k[6], k[7], next);
          std::swap (current, next);
        }
    }
  return current;
}

image_buffer
toneequal_apply (device_chain &chain, const image_buffer &input,
                 const image_buffer &guide, const toneequal_settings &p,
                 const operation_context &context)
{
  const bool mask = context.view && context.view->as<toneequal_view> ().mask;
  // the Gaussian weights can be large with opposite signs. sample their
  // sum in double precision before transferring it to a float device
  const toneequal_curve curve (p);
  auto table
      = std::make_shared<Halide::Runtime::Buffer<float>> (toneequal_samples);
  for (int i = 0; i < toneequal_samples; ++i)
    (*table) (i) = curve (i * 8. / (toneequal_samples - 1) - 8);
  return invoke_image (chain, input.bounds (), input.format (), input.grid (),
                       kernels::toneequal, input, guide, table, int (mask));
}

static operation_guide
_guide (device_chain &chain, const image_buffer &input,
        const toneequal_settings &p, const operation_context &context,
        bool retain)
{
  const auto compute
      = [&] { return toneequal_guide (chain, input, p, context); };
  if (!context.guides)
    return { compute () };
  auto mask = p;
  mask.bands = {};
  mask.smoothing = 0;
  return (*context.guides) (chain, context, mask, retain, compute);
}

static toneequal_reading
_read (device_chain &chain, const operation_guide &guide)
{
  auto reading = toneequal_histogram (chain, guide.pixels);
  if (guide.retained)
    reading.spot = [plane = guide.retained] (
                       point_in<space::input> point) -> std::optional<float>
      {
        // canvas_frame::project already maps to sample centers on this grid
        const auto bounds = plane->bounds ();
        const auto x = std::floor (point.x + .5),
                   y = std::floor (point.y + .5);
        if (!(x >= bounds.x && x < bounds.x + bounds.width && y >= bounds.y
              && y < bounds.y + bounds.height))
          return {};
        device_stats stats{ backend::cpu };
        device_chain host (stats, memory_budget (sizeof (float)), {});
        return toneequal_spot (host, *plane, int (x), int (y));
      };
  return reading;
}

typed_settings
toneequal_report (device_chain &chain, const image_buffer &input,
                  const toneequal_settings &p,
                  const operation_context &context)
{
  return typed_settings (
      _read (chain, _guide (chain, input, p, context, true)));
}

image_buffer
toneequal (device_chain &chain, const image_buffer &input,
           const toneequal_settings &p, const operation_context &context)
{
  const auto guide
      = _guide (chain, input, p, context, context.reading != nullptr);
  if (context.reading)
    context.reading->emplace (_read (chain, guide));
  return toneequal_apply (chain, input, guide.pixels, p, context);
}

toneequal_reading
toneequal_histogram (device_chain &chain, const image_buffer &guide)
{
  auto bins = chain.array<int> ({ 512 });
  chain.submit (kernels::toneequal_histogram, guide, bins);
  chain.read_host (bins);
  const auto bounds = guide.bounds ();
  const int count = bounds.width * bounds.height;
  const int tail = std::max (1, count / 20);
  toneequal_reading r{};
  int total = 0;
  for (int i = 0; i < 512; ++i)
    {
      const int n = (*bins) (i);
      const float ev = 16.f * i / 511 - 10;
      if (total < tail && total + n >= tail)
        r.low = ev;
      if (total <= count - tail && total + n > count - tail)
        r.high = ev;
      r.histogram[std::clamp (int ((ev + 8) * 32), 0, 255)] += n;
      total += n;
    }
  return r;
}

float
toneequal_spot (device_chain &chain, const image_buffer &guide, int x, int y)
{
  auto level = chain.array<float> ({});
  chain.submit (kernels::toneequal_spot, guide, x, y, level);
  chain.read_host (level);
  return std::log2 ((*level) ());
}
}
