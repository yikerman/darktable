/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/demosaic/process.h"

#include "kernels/capture_prepare.h"
#include "kernels/capture_prepare_auto.h"
#include "kernels/capture_radius.h"
#include "kernels/capture_result.h"
#include "kernels/capture_step.h"
#include "kernels/demosaic_amaze.h"
#include "kernels/demosaic_fdc.h"
#include "kernels/demosaic_green_full.h"
#include "kernels/demosaic_green_local.h"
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
#include "kernels/scharr.h"

#include <algorithm>
#include <cmath>

namespace dt
{
namespace
{
constexpr sample_format scalar{ color_model::none, channel_role::coverage };

int
_iterations (int n)
{
  return n + int (.000065f * n * n * n * n);
}

image_buffer
_green (device_chain &chain, const image_buffer &raw, const input_facts &facts,
        green_match method)
{
  const auto frame = facts.active;
  const auto area = raw.bounds ();
  auto current = raw;
  const int column = facts.cfa.at (frame.x, frame.y) != 1;
  if (method == green_match::full || method == green_match::both)
    {
      if (area != frame)
        throw std::invalid_argument (
            "green equilibration needs the whole mosaic");
      current
          = invoke_image (&chain, area, raw.format (), raw.grid (),
                          kernels::demosaic_green_full, raw, column, 0, 0.f);
    }
  if (method == green_match::local || method == green_match::both)
    {
      // choose the first green in column order on the full active sensor
      const int x = (area.x - frame.x) & 1,
                y = ((area.y - frame.y) & 1) ^ column;
      current = invoke_image (&chain, area, raw.format (), raw.grid (),
                              kernels::demosaic_green_local, current, x, y,
                              .0001f * facts.iso);
    }
  return current;
}

image_buffer
_interpolate (device_chain &chain, const image_buffer &raw,
              const mosaic_pattern &sites, const demosaic &d,
              const white_balance &balance, bool pure, sample_format output,
              const sensor_columns &columns)
{
  const auto [a, b, c] = sites.words;
  const auto &g = balance.gains;
  const float scale = std::max ({ g[0], g[1], g[2] });
  const auto run = [&] (const auto &kernel, auto... args)
    {
      return invoke_image (&chain, raw.bounds (), output, raw.grid (), kernel,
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
    rgb = invoke_image (&chain, rgb.bounds (), rgb.format (), rgb.grid (),
                        kernels::demosaic_smooth, rgb);
  return rgb;
}

image_buffer
_dual (device_chain &chain, const image_buffer &rgb, const image_buffer &raw,
       const mosaic_pattern &sites, const white_balance &balance, float level)
{
  const auto area = raw.bounds ();
  const auto &g = balance.gains;
  auto edges
      = invoke_image (&chain, area, scalar, raw.grid (), kernels::scharr, rgb,
                      1 / g[0], 1 / g[1], 1 / g[2]);
  const auto weights
      = invoke_image (&chain, area, scalar, raw.grid (), kernels::detail_mask,
                      edges, .005f * std::pow (level, 1.1f), 1);
  const auto [a, b, c] = sites.words;
  auto low
      = invoke_image (&chain, area, rgb.format (), raw.grid (),
                      kernels::demosaic_linear, raw, sites.filters, a, b, c);
  low = _smooth (chain, low, 2);
  return invoke_image (&chain, area, rgb.format (), raw.grid (),
                       kernels::demosaic_mix, rgb, low, weights, 0);
}

auto
_estimate (device_chain &chain, const image_buffer &original,
           const mosaic_pattern &sites, const white_balance &balance)
{
  const auto frame = original.bounds ();
  const auto [a, b, c] = sites.words;
  const auto &g = balance.gains;
  auto radius = chain.array<float> ({});
  const int x = frame.width / 30 * 6, y = frame.height / 30 * 6;
  chain.submit (kernels::capture_radius, original, sites.filters, a, b, c,
                1 / std::max (1.f, g[0]), 1 / std::max (1.f, g[1]),
                1 / std::max (1.f, g[2]), frame.x + x, frame.y + y,
                frame.width * 4 / 5 - x, frame.height * 4 / 5 - y,
                sites.green_x, sites.green_y, radius);
  return radius;
}

image_buffer
_sharpen (device_chain &chain, const image_buffer &rgb,
          const image_buffer &raw, const image_buffer &original,
          const input_facts &facts, const mosaic_pattern &sites,
          const white_balance &balance, const demosaic &p)
{
  const auto [a, b, c] = sites.words;
  const auto &g = balance.gains;
  const auto r = raw.bounds (), frame = facts.active;
  const float sensitivity
      = p.radius ? p.sensitivity
                 : std::floor (100 * capture_sensitivity (facts)) * .01f;
  const float offset = -2.5f + 60 * sensitivity * sensitivity;
  const float cutoff = std::expm1 ((offset - std::log (99.f)) / 200);
  const float boost = (1 + 8 * p.center * p.center) * p.boost;
  auto luma = chain.allocate (r, scalar), mask = chain.allocate (r, scalar),
       index = chain.allocate (r, scalar);
  auto prepare = [&] (const auto &kernel, const auto &radius)
    {
      chain.submit<3> (kernel, rgb, raw, sites.filters, a, b, c, .9f * g[0],
                       .9f * g[1], .9f * g[2], offset,
                       cutoff > 0.f ? cutoff * cutoff : -1.f,
                       frame.x + frame.width / 2, frame.y + frame.height / 2,
                       radius, boost, p.center, luma, mask, index);
    };
  if (!p.radius && frame.width >= 1000 && frame.height >= 1000)
    {
      if (frame != r)
        throw std::invalid_argument (
            "automatic sharpening needs the complete sensor");
      auto radius = _estimate (chain, original, sites, balance);
      prepare (kernels::capture_prepare_auto, radius);
    }
  else
    prepare (kernels::capture_prepare, p.radius ? p.radius : .5f);

  auto estimate = luma;
  const int count = _iterations (p.iterations);
  for (int i = 0; i < count; ++i)
    {
      auto ratio = invoke_image (&chain, r, scalar, raw.grid (),
                                 kernels::capture_step, estimate, luma, mask,
                                 index, 1);
      estimate = invoke_image (&chain, r, scalar, raw.grid (),
                               kernels::capture_step, ratio, estimate, mask,
                               index, 0);
    }
  return invoke_image (&chain, r, rgb.format (), raw.grid (),
                       kernels::capture_result, rgb, luma, estimate, mask,
                       0.f);
}
}

float
capture_sensitivity (const input_facts &facts)
{
  const float base = facts.white > 14000  ? .3f
                     : facts.white > 4096 ? .32f
                                          : .4f;
  return base - .000125f * (600 - std::clamp (facts.iso, 100.f, 1000.f));
}

void
resolve_sensor (prepared_mosaic &sensor, const input_facts &facts,
                std::stop_token stop)
{
  auto &p = sensor.method;
  if (p.passthrough ())
    return;
  if (p.sharpen && !p.radius)
    {
      p.sensitivity = std::floor (100 * capture_sensitivity (facts)) * .01f;
      p.radius = .5f;
      if (facts.active.width >= 1000 && facts.active.height >= 1000)
        {
          const auto result = run_device (
              backend::cpu, memory_budget (SIZE_MAX), stop,
              [&] (device_chain &chain)
                {
                  return _estimate (chain, sensor.pixels,
                                    mosaic_pattern (facts), sensor.balance);
                });
          p.radius = (*result.pixels) ();
        }
    }
  if (p.greens == green_match::full || p.greens == green_match::both)
    {
      sensor.pixels = run_device (backend::cpu, memory_budget (SIZE_MAX), stop,
                                  [&] (device_chain &chain)
                                    {
                                      return _green (chain, sensor.pixels,
                                                     facts, green_match::full);
                                    })
                          .pixels;
      p.greens = p.greens == green_match::both ? green_match::local
                                               : green_match::none;
    }
}

operation_support
demosaic_support (const demosaic &p, bool detail)
{
  int radius = 0;
  std::size_t floats = 8;
  using enum reconstruction;
  switch (p.method)
    {
    case ppg:
      radius = p.median > 0 ? 7 : 4;
      break;
    case rcd:
    case rcd_dual:
      radius = 10;
      floats = 12;
      break;
    // AMaZE restarts its scans in 128-sample blocks with a 16-sample halo
    case amaze:
    case amaze_dual:
      radius = 144;
      floats = 80;
      break;
    case lmmse:
      radius = 20;
      floats = 48;
      break;
    case vng:
    case vng4:
      radius = 2;
      floats = 16;
      break;
    case markesteijn:
      radius = 12;
      floats = 64;
      break;
    case markesteijn3:
    case markesteijn_dual:
      radius = 17;
      floats = 96;
      break;
    case fdc:
      radius = 13;
      floats = 64;
      break;
    case monochrome:
    case photosites:
      return { detail ? 2 : 0 };
    }
  if (p.greens == green_match::local || p.greens == green_match::both)
    radius += 2;
  if (p.dual () && p.dual_threshold > 0)
    {
      radius += 6;
      floats += 18;
    }
  if (p.sharpen)
    {
      const int passes = _iterations (p.iterations);
      radius += 8 * (1 + passes);
      floats += 9 + 2 * passes;
    }
  if (!p.dual ())
    {
      radius += p.smooth;
      floats += 4 * p.smooth;
    }
  if (detail)
    radius += 2;
  if (p.greens == green_match::full || p.greens == green_match::both
      || (p.sharpen && !p.radius))
    radius = -1;
  return { radius, floats * 2 * sizeof (float) };
}

image_buffer
reconstruct (device_chain &chain, const image_buffer &mosaic,
             const input_facts &facts, const demosaic &params,
             const white_balance &balance, sample_format output,
             const sensor_columns &columns)
{
  const auto kind = facts.kind ();
  if (!params.valid (kind) || mosaic.format ().role != channel_role::sensor
      || output.model != color_model::rgb
      || (kind == input_kind::xtrans) != facts.xtrans.has_value ())
    throw std::invalid_argument ("incompatible sensor reconstruction");
  const mosaic_pattern sites (facts);
  const auto raw = params.passthrough ()
                       ? mosaic
                       : _green (chain, mosaic, facts, params.greens);
  auto rgb = _interpolate (chain, raw, sites, params, balance,
                           facts.iso > params.fdc_iso, output, columns);
  if (!params.passthrough () && params.sharpen)
    rgb = _sharpen (chain, rgb, raw, mosaic, facts, sites, balance, params);
  if (params.dual () && params.dual_threshold > 0)
    rgb = _dual (chain, rgb, raw, sites, balance, params.dual_threshold);
  if (params.gain_map && facts.post_gain)
    {
      const auto &map = *facts.post_gain;
      using table = Halide::Runtime::Buffer<float>;
      auto gains = std::make_shared<table> (
          table::make_interleaved (const_cast<float *> (map.values.data ()),
                                   map.width, map.height, map.channels));
      const auto r = raw.bounds ();
      rgb = invoke_image (&chain, r, rgb.format (), rgb.grid (),
                          kernels::dng_gain_map, rgb, gains, float (r.x),
                          float (r.y), 1.f, float (facts.full.width),
                          float (facts.full.height), map.origin_x,
                          map.origin_y, map.scale_x, map.scale_y);
    }
  return params.passthrough () || params.dual ()
             ? rgb
             : _smooth (chain, rgb, params.smooth);
}
}
