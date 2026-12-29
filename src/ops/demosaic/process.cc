/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/capture_prepare.h"
#include "kernels/capture_radius.h"
#include "kernels/capture_result.h"
#include "kernels/capture_step.h"
#include "kernels/demosaic_amaze.h"
#include "kernels/demosaic_box.h"
#include "kernels/demosaic_fdc.h"
#include "kernels/demosaic_green_local.h"
#include "kernels/demosaic_green_scale.h"
#include "kernels/demosaic_green_sums.h"
#include "kernels/demosaic_linear.h"
#include "kernels/demosaic_lmmse.h"
#include "kernels/demosaic_markesteijn.h"
#include "kernels/demosaic_markesteijn3.h"
#include "kernels/demosaic_mix.h"
#include "kernels/demosaic_passthrough.h"
#include "kernels/demosaic_ppg.h"
#include "kernels/demosaic_rcd.h"
#include "kernels/demosaic_smooth.h"
#include "kernels/demosaic_vng.h"
#include "kernels/detail_mask.h"
#include "kernels/dng_gain_map.h"
#include "kernels/projective.h"
#include "kernels/reorient.h"
#include "kernels/scharr.h"
#include "ops/demosaic/capture.h"
#include "ops/demosaic/settings.h"
#include "runtime/camera.h"
#include "runtime/mosaic.h"
#include "runtime/operation.h"

#include <algorithm>
#include <cmath>

namespace dt::ops
{
int demosaic_passes (const demosaic_settings &p);

namespace
{
constexpr sample_format scalar{ color_model::none, channel_role::coverage };

// the column of the first green in the first row of the sensor
int
_green_column (const operation_context &context)
{
  const auto &frame = context.frame;
  return frame.facts->cfa.at (frame.bounds.x, frame.bounds.y) != 1;
}

image_buffer
_green (device_chain &chain, const image_buffer &raw,
        const demosaic_settings &p, const operation_context &context)
{
  const pixel_rect frame = context.frame.bounds;
  const auto area = raw.bounds ();
  const int column = _green_column (context);
  auto current = raw;
  if (p.full_greens () && p.measured->green_ratio)
    current = invoke_image (
        chain, area, raw.format (), raw.grid (), kernels::demosaic_green_scale,
        raw, column, frame.x, frame.y, frame.x + frame.width - 1,
        frame.y + frame.height - 1, *p.measured->green_ratio);
  if (p.greens == green_match::local || p.greens == green_match::both)
    {
      // choose the first green in column order on the full active sensor
      const int x = (area.x - frame.x) & 1,
                y = ((area.y - frame.y) & 1) ^ column;
      current = invoke_image (chain, area, raw.format (), raw.grid (),
                              kernels::demosaic_green_local, current, x, y,
                              .0001f * context.frame.facts->iso);
    }
  return current;
}

image_buffer
_interpolate (device_chain &chain, const image_buffer &raw,
              const mosaic_pattern &sites, const demosaic_settings &d,
              const sensor_levels &g, bool pure, sample_format output,
              const sensor_columns &columns)
{
  const auto [a, b, c] = sites.words;
  const float scale = std::max ({ g[0], g[1], g[2] });
  const auto run = [&] (const auto &kernel, auto... args)
    {
      return invoke_image (chain, raw.bounds (), output, raw.grid (), kernel,
                           raw, sites.filters, args...);
    };
  const auto combine = [&] (const auto &kernel, int mode)
    {
      return std::apply ([&] (auto... column)
                           { return run (kernel, a, b, c, mode, column...); },
                         columns);
    };
  using enum reconstruction;
  switch (d.method)
    {
    case ppg:
      return run (kernels::demosaic_ppg, d.median);
    case rcd:
    case rcd_dual:
      return run (kernels::demosaic_rcd, scale);
    case amaze:
    case amaze_dual:
      return run (kernels::demosaic_amaze, std::min ({ g[0], g[1], g[2] }));
    case lmmse:
      return run (kernels::demosaic_lmmse, scale, d.refine);
    case monochrome:
    case photosites:
      return combine (kernels::demosaic_passthrough, d.method == photosites);
    case vng:
    case vng4:
      return combine (kernels::demosaic_vng, sites.colors == 4);
    case markesteijn:
      return run (kernels::demosaic_markesteijn, a, b, c, sites.green_x,
                  sites.green_y);
    case markesteijn3:
    case markesteijn_dual:
      return run (kernels::demosaic_markesteijn3, a, b, c, sites.green_x,
                  sites.green_y);
    case fdc:
      return run (kernels::demosaic_fdc, a, b, c, sites.green_x, sites.green_y,
                  int (pure));
    }
  throw std::invalid_argument ("unknown sensor reconstruction");
}

image_buffer
_smooth (device_chain &chain, image_buffer rgb, int count)
{
  for (int i = 0; i < count; ++i)
    rgb = invoke_image (chain, rgb.bounds (), rgb.format (), rgb.grid (),
                        kernels::demosaic_smooth, rgb);
  return rgb;
}

image_buffer
_dual_weights (device_chain &chain, const image_buffer &rgb,
               const sensor_levels &g, float level)
{
  const auto area = rgb.bounds ();
  auto edges = invoke_image (chain, area, scalar, rgb.grid (), kernels::scharr,
                             rgb, 1 / g[0], 1 / g[1], 1 / g[2]);
  return invoke_image (chain, area, scalar, rgb.grid (), kernels::detail_mask,
                       edges, .005f * std::pow (level, 1.1f), 1);
}

image_buffer
_dual (device_chain &chain, const image_buffer &rgb, const image_buffer &raw,
       const mosaic_pattern &sites, const image_buffer &weights)
{
  const auto area = raw.bounds ();
  const auto [a, b, c] = sites.words;
  auto low
      = invoke_image (chain, area, rgb.format (), raw.grid (),
                      kernels::demosaic_linear, raw, sites.filters, a, b, c);
  low = _smooth (chain, low, 2);
  return invoke_image (chain, area, rgb.format (), raw.grid (),
                       kernels::demosaic_mix, rgb, low, weights);
}

image_buffer
_sharpen (device_chain &chain, const image_buffer &rgb,
          const image_buffer &raw, const mosaic_pattern &sites,
          const demosaic_settings &p, const operation_context &context)
{
  const auto [a, b, c] = sites.words;
  const auto &g = context.saturation;
  const auto r = raw.bounds ();
  const pixel_rect frame = context.frame.bounds;
  const float radius = p.measured ? p.measured->radius : p.radius,
              sensitivity
              = p.measured ? p.measured->sensitivity : p.sensitivity;
  const float offset = -2.5f + 60 * sensitivity * sensitivity;
  const float cutoff = std::expm1 ((offset - std::log (99.f)) / 200);
  const float boost = (1 + 8 * p.center * p.center) * p.boost;
  auto luma = chain.allocate (r, scalar), mask = chain.allocate (r, scalar),
       index = chain.allocate (r, scalar);
  const bool show_radius
      = context.view
        && context.view->as<demosaic_view> ().mask == demosaic_mask::radius;
  chain.submit<3> (
      kernels::capture_prepare, rgb, raw, sites.filters, a, b, c, .9f * g[0],
      .9f * g[1], .9f * g[2], offset, cutoff > 0.f ? cutoff * cutoff : -1.f,
      frame.x + frame.width / 2, frame.y + frame.height / 2,
      std::min (frame.width, frame.height) / 2, radius, boost, p.center,
      show_radius ? 1.f / 255.f : 1.f, luma, mask, index);
  if (context.view)
    {
      *context.raster = show_radius ? index : mask;
      return rgb;
    }

  auto estimate = luma;
  const int count = demosaic_passes (p);
  for (int i = 0; i < count; ++i)
    {
      auto ratio
          = invoke_image (chain, r, scalar, raw.grid (), kernels::capture_step,
                          estimate, luma, mask, index, 1);
      estimate
          = invoke_image (chain, r, scalar, raw.grid (), kernels::capture_step,
                          ratio, estimate, mask, index, 0);
    }
  return invoke_image (chain, r, rgb.format (), raw.grid (),
                       kernels::capture_result, rgb, luma, estimate, mask);
}
}

static demosaic_settings::measurement
_measure_capture (device_chain &chain, const image_buffer &complete,
                  const operation_context &context)
{
  const auto frame = complete.bounds ();
  const auto &facts = *context.frame.facts;
  const float sensitivity
      = std::floor (100 * capture_sensitivity (facts)) * .01f;
  if (frame.width < 1000 || frame.height < 1000)
    return { .5f, sensitivity };
  auto radius = chain.array<float> ({});
  const mosaic_pattern sites (facts);
  const auto [a, b, c] = sites.words;
  const auto &g = context.saturation;
  const int x = frame.width / 30 * 6, y = frame.height / 30 * 6;
  chain.submit (kernels::capture_radius, complete, sites.filters, a, b, c,
                1 / std::max (1.f, g[0]), 1 / std::max (1.f, g[1]),
                1 / std::max (1.f, g[2]), frame.x + x, frame.y + y,
                frame.width * 4 / 5 - x, frame.height * 4 / 5 - y,
                sites.green_x, sites.green_y, radius);
  chain.read_host (radius);
  return { (*radius) (), sensitivity };
}

typed_settings
capture_analysis (device_chain &chain, const image_buffer &complete,
                  const bound_operation &, const operation_context &context,
                  const memory_budget &, std::stop_token)
{
  return typed_settings (_measure_capture (chain, complete, context));
}

static std::optional<float>
_measure_greens (const image_buffer &complete,
                 const operation_context &context)
{
  const auto sums = on_host (
      [&] (device_chain &chain)
        {
          auto pair = chain.array<float> ({ 2 });
          chain.submit (kernels::demosaic_green_sums, complete,
                        _green_column (context), pair);
          return pair;
        });
  const float a = (*sums) (0), b = (*sums) (1), ratio = b / a;
  return a > 0 && b > 0 && std::isnormal (ratio) ? std::optional{ ratio }
                                                 : std::nullopt;
}

demosaic_settings
demosaic_resolve (const image_buffer &complete, const demosaic_settings &input,
                  const operation_context &context)
{
  auto p = input;
  if (!p.measures (context.frame.facts->kind (), context.frame.monitor_codes))
    return p;
  auto &found = p.measured.emplace (p.radius, p.sensitivity);
  if (p.automatic_radius ())
    {
      device_stats stats{ backend::cpu };
      device_chain chain (stats, memory_budget (SIZE_MAX), {});
      found = _measure_capture (chain, complete, context);
    }
  if (!context.frame.monitor_codes && p.full_greens ())
    found.green_ratio = _measure_greens (complete, context);
  return p;
}

static image_buffer
_orient (device_chain &chain, const image_buffer &plane,
         const operation_context &context)
{
  const auto &facts = *context.frame.facts;
  if (facts.fuji_rotation_pos)
    {
      // the affine inverse includes EXIF, so only one sampling pass is needed
      const auto filter = context.filters.warp;
      const auto map = facts.sensor_geometry (context.frame.bounds);
      const auto o = map.reverse ({ 0, 0 }), x = map.reverse ({ 1, 0 }),
                 y = map.reverse ({ 0, 1 });
      return invoke_image (
          chain, context.window, plane.format (), plane.grid (),
          kernels::projective, plane, float (x.x - o.x), float (y.x - o.x),
          float (o.x), float (x.y - o.y), float (y.y - o.y), float (o.y), 0.f,
          0.f, 1.f, 0.f, 0.f, 1.f, filter_width (filter), is_lanczos (filter));
    }

  // turn the part of the computed area that the window shows
  const auto shown = grid_map (context.frame.bounds, facts.exif_orientation)
                         .required (context.window)
                         .value ();
  const grid_map turn (shown, facts.exif_orientation);
  const auto area = plane.bounds ();
  return invoke_image (chain, context.window, plane.format (), plane.grid (),
                       kernels::reorient, plane, turn.transpose,
                       turn.x0 + shown.x - area.x, turn.y0 + shown.y - area.y,
                       turn.dx, turn.dy);
}

image_buffer
demosaic (device_chain &chain, const image_buffer &mosaic,
          const demosaic_settings &p, const operation_context &context)
{
  const auto &facts = *context.frame.facts;
  if (mosaic.format ().role == channel_role::coverage)
    return _orient (chain, mosaic, context);
  const mosaic_pattern sites (facts);
  const bool diagnostic = context.frame.monitor_codes;
  pre (!p.measures (facts.kind (), diagnostic));
  if (context.view
      && !p.supports (context.view->as<demosaic_view> ().mask, facts.kind ()))
    throw std::invalid_argument ("unavailable demosaic mask");
  const auto raw = diagnostic || context.view || p.passthrough ()
                       ? mosaic
                       : _green (chain, mosaic, p, context);
  // site codes use the 3x3 box before capture sharpening and gain maps
  // (demosaic.c:1061-1119)
  const auto [a, b, c] = sites.words;
  auto rgb
      = diagnostic
            ? invoke_image (chain, raw.bounds (), context.rgb, raw.grid (),
                            kernels::demosaic_box, raw, sites.filters, a, b, c)
            : _interpolate (chain, raw, sites, p, context.saturation,
                            facts.iso > p.fdc_iso, context.rgb,
                            combined_colors (facts.kind ())
                                ? camera_to_working (context)
                                : camera_rgb);
  if (context.view
      && context.view->as<demosaic_view> ().mask == demosaic_mask::dual)
    *context.raster
        = _dual_weights (chain, rgb, context.sensor_gains, p.dual_threshold);
  else
    {
      if (p.supports_capture (facts.kind ()) && p.sharpen)
        rgb = _sharpen (chain, rgb, raw, sites, p, context);
      if (!diagnostic && !context.view && p.dual () && p.dual_threshold > 0)
        rgb = _dual (chain, rgb, raw, sites,
                     _dual_weights (chain, rgb, context.sensor_gains,
                                    p.dual_threshold));
    }
  if (p.gain_map && facts.post_gain)
    {
      const auto &map = *facts.post_gain;
      using table = Halide::Runtime::Buffer<float>;
      auto gains = std::make_shared<table> (
          table::make_interleaved (const_cast<float *> (map.values.data ()),
                                   map.width, map.height, map.channels));
      const auto r = raw.bounds ();
      rgb = invoke_image (chain, r, rgb.format (), rgb.grid (),
                          kernels::dng_gain_map, rgb, gains, float (r.x),
                          float (r.y), 1.f, float (facts.full.width),
                          float (facts.full.height), map.origin_x,
                          map.origin_y, map.scale_x, map.scale_y);
    }
  if (context.view)
    *context.raster = _orient (chain, **context.raster, context);
  else if (!diagnostic && !p.passthrough () && !p.dual ())
    rgb = _smooth (chain, rgb, p.smooth);

  return _orient (chain, rgb, context);
}
}
