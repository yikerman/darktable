/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/lens_gain.h"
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
  const bool coverage = input.format ().role == channel_role::coverage;
  const bool geometry_only = context.frame.monitor_codes || coverage;
  std::optional<image_buffer> gain;
  const float cx = plan.center.x, cy = plan.center.y;
  auto data = input;
  if (!geometry_only && (context.view || p.v_strength > 0))
    {
      constexpr int samples = 512;
      auto spline = std::make_shared<table> (samples);
      const double b = 1 + 10 * p.v_radius;
      for (int i = 0; i < samples; ++i)
        (*spline) (i) = p.v_steepness
                        * (1
                           - std::tanh (b * (1 - double (i) / (samples - 1)))
                                 / std::tanh (b));
      const float strength = 2 * p.v_strength;
      if (context.view)
        gain = invoke_image (
            chain, plan.warp ? input.bounds () : pixel_rect (context.window),
            { color_model::none, channel_role::coverage }, input.grid (),
            kernels::lens_gain, spline, cx, cy, plan.inv_radius,
            strength / lens_view::mask_scale);
      if (p.v_strength > 0)
        data = invoke_image (chain, data.bounds (), data.format (),
                             data.grid (), kernels::lens_manual, data, spline,
                             cx, cy, plan.inv_radius, strength);
    }
  const bool vignette = !geometry_only && (plan.applied & 2);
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
      const auto warp = [&] (const auto &kernel, const auto &...calibration)
        {
          const auto project = [&] (const image_buffer &source)
            {
              // the gain follows green to the image edge. only inherited
              // coverage is zero beyond the photograph
              const bool green = geometry_only || source.channels () == 1;
              return invoke_image (chain, context.window, source.format (),
                                   source.grid (), kernel, source,
                                   calibration..., green, !coverage, width,
                                   lanczos);
            };
          data = project (data);
          if (gain)
            gain = project (*gain);
        };
      if (plan.embedded)
        {
          const auto &profile = *plan.embedded;
          warp (kernels::lens_metadata_warp, _curve (profile.radii),
                _curve (profile.factors), cx, cy, plan.inv_radius,
                1 / p.scale_md);
        }
      else
        warp (kernels::lensfun_warp,
              _calibration (context.window, [&] (pixel_point q)
                              { return plan.coordinates (q); }));
    }
  else
    data = window_of (chain, data, context.window);
  if (vignette && reverse)
    data = shade ();
  if (gain)
    *context.raster = std::move (gain);
  return data;
}
}
