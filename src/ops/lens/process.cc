/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/lens_manual.h"
#include "kernels/lens_metadata_vignette.h"
#include "kernels/lens_metadata_warp.h"
#include "kernels/lensfun_vignette.h"
#include "kernels/lensfun_warp.h"
#include "ops/lens/calibration.h"
#include "runtime/operation.h"
#include "runtime/spatial.h"

namespace dt::ops
{
namespace
{
using table = Halide::Runtime::Buffer<float>;

auto
_curve (const std::vector<float> &data)
{
  auto values = std::make_shared<table> (int (data.size ()));
  std::ranges::copy (data, values->data ());
  return values;
}

// Lensfun accumulates error when advancing along a row. query absolute
// coordinates so tile boundaries never change calibration (lens.cc:1131)
auto
_calibration (pixel_rect r, auto lookup)
{
  constexpr int channels
      = std::tuple_size_v<decltype (lookup (pixel_point{}))>;
  auto values = std::make_shared<table> (
      table::make_interleaved (r.width, r.height, channels));
  values->set_min (r.x, r.y, 0);
  auto *item = values->data ();
  for (int y = r.y; y < r.y + r.height; ++y)
    for (int x = r.x; x < r.x + r.width; ++x)
      item = std::ranges::copy (lookup (pixel_point{ double (x), double (y) }),
                                item)
                 .out;
  return values;
}
}

image_buffer
lens (device_chain &chain, const image_buffer &input,
      const lens_settings &settings, const operation_context &context)
{
  const lens_calibration plan (settings, context.frame);
  const auto &p = plan.settings;
  const bool geometry_only = context.frame.monitor_codes
                             || input.format ().role == channel_role::coverage;
  const bool display = context.view && context.view->as<lens_view> ().vignette;
  const float cx = plan.center.x, cy = plan.center.y;
  auto data = input;
  if (!geometry_only && (display || p.v_strength > 0))
    {
      constexpr int samples = 512;
      auto spline = std::make_shared<table> (samples);
      const double b = 1 + 10 * p.v_radius;
      for (int i = 0; i < samples; ++i)
        (*spline) (i) = p.v_steepness
                        * (1
                           - std::tanh (b * (1 - double (i) / (samples - 1)))
                                 / std::tanh (b));
      data = invoke_image (chain, data.bounds (), data.format (), data.grid (),
                           kernels::lens_manual, data, spline, cx, cy,
                           plan.inv_radius, 2 * p.v_strength, display);
    }
  const bool vignette = !geometry_only && !display && (plan.applied & 2);
  const bool reverse = plan.profile && p.inverse == lens_mode::distort;
  const auto shade = [&]
    {
      if (plan.embedded)
        {
          const auto &profile = *plan.embedded;
          return invoke_image (chain, data.bounds (), data.format (),
                               data.grid (), kernels::lens_metadata_vignette,
                               data, _curve (profile.vig_radii),
                               _curve (profile.vignette), cx, cy,
                               plan.inv_radius);
        }
      return invoke_image (chain, data.bounds (), data.format (), data.grid (),
                           kernels::lensfun_vignette, data,
                           _calibration (data.bounds (), [&] (pixel_point q)
                                           { return plan.gain (q); }));
    };
  if (vignette && !reverse)
    data = shade ();
  if (plan.warp)
    {
      const auto filter = p.interpolation == lens_filter::preference
                              ? context.filters.warp
                              : pixel_filter (p.interpolation);
      const int width = filter_width (filter);
      const bool lanczos = is_lanczos (filter);
      if (plan.embedded)
        {
          const auto &profile = *plan.embedded;
          data = invoke_image (
              chain, context.window, data.format (), data.grid (),
              kernels::lens_metadata_warp, data, _curve (profile.radii),
              _curve (profile.factors), cx, cy, plan.inv_radius,
              1 / p.scale_md, geometry_only, width, lanczos);
        }
      else
        data = invoke_image (chain, context.window, data.format (),
                             data.grid (), kernels::lensfun_warp, data,
                             _calibration (context.window, [&] (pixel_point q)
                                             { return plan.coordinates (q); }),
                             geometry_only, width, lanczos);
    }
  else
    data = window_of (chain, data, context.window);
  if (vignette && reverse)
    data = shade ();
  return data;
}
}
