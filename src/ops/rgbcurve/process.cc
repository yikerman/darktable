/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/rgbcurve.h"
#include "kernels/rgbcurve_chart.h"
#include "kernels/rgbcurve_linked.h"
#include "kernels/rgbcurve_norm.h"
#include "runtime/analysis.h"
#include "runtime/operation.h"
#include "runtime/point.h"
#include "settings.h"

namespace dt::ops
{
namespace
{
using buffer = Halide::Runtime::Buffer<float>;

struct table
{
  std::shared_ptr<buffer> samples = std::make_shared<buffer> (65536);
  std::array<float, 3> fit;

  explicit table (const rgb_curve &curve)
  {
    std::span<float> values (samples->data (), 65536);
    sample_curve (curve.points, curve.method, values);
    fit = curve_fit (values, curve.points.back ().x);
  }
};
}

typed_settings
rgbcurve_report (device_chain &chain, const image_buffer &input,
                 const rgbcurve_settings &settings,
                 const operation_context &context)
{
  return typed_settings (input_histogram (
      chain, input,
      settings.compensate_middle_grey ? context.working : DT_COLORSPACE_NONE));
}

image_buffer
rgbcurve (device_chain &chain, const image_buffer &input,
          const rgbcurve_settings &settings, const operation_context &context)
{
  if (context.reading)
    *context.reading = rgbcurve_report (chain, input, settings, context);
  auto p = settings;
  p.compensate (false);
  const auto &m = working_profile (context.working).to_xyz;
  auto output
      = chain.allocate (input.bounds (), input.format (), input.grid ());
  if (p.channels[0].method == interpolation::linear)
    {
      const auto &points = p.channels[0].points;
      auto knots = std::make_shared<buffer> (2, int (points.size ()));
      for (std::size_t i = 0; i < points.size (); ++i)
        {
          (*knots) (0, int (i)) = float (points[i].x);
          (*knots) (1, int (i)) = float (points[i].y);
        }
      chain.submit (kernels::rgbcurve_chart, input, knots, m[1], m[4], m[7],
                    output);
      return output;
    }
  const table r (p.channels[0]);
  if (p.mode == rgbcurve_mode::independent)
    {
      const table g (p.channels[1]), b (p.channels[2]);
      chain.submit (kernels::rgbcurve, input, r.samples, g.samples, b.samples,
                    r.fit[0], r.fit[1], r.fit[2], g.fit[0], g.fit[1], g.fit[2],
                    b.fit[0], b.fit[1], b.fit[2], output);
    }
  else if (!p.preserve_colors)
    chain.submit (kernels::rgbcurve_linked, input, r.samples, r.fit[0],
                  r.fit[1], r.fit[2], output);
  else
    chain.submit (kernels::rgbcurve_norm, input, r.samples, r.fit[0], r.fit[1],
                  r.fit[2], p.preserve_colors, m[1], m[4], m[7], output);
  return output;
}
}
