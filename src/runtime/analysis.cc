/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/analysis.h"

#include "runtime/point.h"
#include "runtime/spatial.h"

#include "dt_hl_histogram_raw_cpu.h"
#include "dt_hl_histogram_raw_float_cpu.h"
#include "dt_hl_raw_quantile_cpu.h"
#include "kernels/histogram_grey.h"
#include "kernels/histogram_lab.h"
#include "kernels/histogram_rgb.h"
#include "kernels/picker_blur.h"
#include "kernels/picker_lch_summary.h"
#include "kernels/picker_summary.h"
#include "kernels/rgblevels_measure.h"
#include "kernels/rgblevels_measure_norm.h"
#include "kernels/waveform_lab.h"
#include "kernels/waveform_rgb.h"

#include <HalideBuffer.h>
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace dt
{
using Halide::Runtime::Buffer;

raw_histogram
analyze_raw (const decoded_image &input)
{
  const auto &facts = input.facts;
  return analyze_raw (input, { facts.active, facts.black, facts.white });
}

raw_histogram
analyze_raw (const decoded_image &input, const sensor_readout &sensor)
{
  if (!input.facts.mosaic () || input.facts.quality != decode_quality::full)
    throw std::invalid_argument ("the histogram needs the full sensor");

  constexpr int bins = 65536;
  std::vector<std::uint32_t> counts (bins);
  Buffer<std::uint32_t, 2> output (counts.data (), 1, bins);
  const auto &b = sensor.black;
  float black = (b[0] + b[1] + b[2] + b[3]) * .25f, white = sensor.white;
  int error = 0;
  if (input.integer_mosaic ())
    {
      const auto active = input.raw ().crop (sensor.active);
      error = dt_hl_histogram_raw_cpu (active.raw (), output.raw_buffer ());
    }
  else
    {
      const auto active
          = std::get<image_buffer> (input.pixels).crop (sensor.active);
      const float scale = (bins - 1) / white;
      error = dt_hl_histogram_raw_float_cpu (active.raw (), scale,
                                             output.raw_buffer ());
      black *= scale;
      white = bins - 1;
    }
  if (error)
    throw std::runtime_error ("sensor histogram failed");

  // deflicker uses the rounded sensor-wide black level
  // (src/iop/rawprepare.c:849-854)
  black = std::round (black);
  if (!(black < white))
    throw std::invalid_argument ("invalid deflicker range");
  return { sensor.active, black, white, std::move (counts) };
}

float
deflicker_ev (const raw_histogram &h, float percentile, float target)
{
  // integer ceil preserves the exact cumulative threshold even above 2^24
  // samples
  const auto samples = double (h.domain.width) * h.domain.height;
  const auto rank = std::uint32_t (std::ceil (samples * percentile / 100.));
  Buffer<const std::uint32_t, 2> counts (h.counts.data (), 1,
                                         int (h.counts.size ()));
  Buffer<int, 1> code (1);
  if (dt_hl_raw_quantile_cpu (counts.raw_buffer (), rank, code.raw_buffer ()))
    throw std::runtime_error ("deflicker percentile failed");

  // below-black codes remain valid. one sensor code is the lower EV bound.
  return target
         - std::log2 (std::max (1.f, code (0) - h.black)
                      / (h.white - h.black));
}

void
scope_counts::hold (memory_budget::claim memory)
{
  struct storage
  {
    memory_budget::claim memory;
    std::shared_ptr<const std::uint32_t[]> data;
  };
  auto owner
      = std::make_shared<storage> (std::move (memory), std::move (counts));
  counts = { owner, owner->data.get () };
}

std::uint32_t
scope_counts::at (int channel, int bin, int column) const
{
  if (channel < 0 || channel >= 3 || bin < 0 || bin >= bins || column < 0
      || column >= columns)
    throw std::out_of_range ("invalid scope coordinate");
  return counts[(column * bins + bin) * 4 + channel];
}

static picker_values
_pick (device_chain &chain, const image_buffer &region,
       measurement_space space)
{
  const auto r = region.bounds ();
  const auto table = chain.array<float> ({ 3, 3 });
  chain.submit (space == measurement_space::lch ? kernels::picker_lch_summary
                                                : kernels::picker_summary,
                region, r.x, r.width, table);
  chain.read_host (table);
  const auto &out = *table;
  return { { out (0, 0), out (1, 0), out (2, 0) },
           { out (0, 1), out (1, 1), out (2, 1) },
           { out (0, 2), out (1, 2), out (2, 2) } };
}

static scope_counts
_scope (device_chain &chain, const image_buffer &region, bool waveform,
        dt_colorspaces_color_profile_type_t middle_gray)
{
  const bool rgb = region.format ().model != color_model::lab;
  const int columns = waveform ? region.bounds ().width : 1;
  std::vector<int> extents{ 4, scope_counts::bins };
  if (waveform)
    extents.push_back (columns);
  const auto table = chain.array<std::uint32_t> (extents);
  if (waveform)
    {
      table->set_min (0, 0, region.bounds ().x);
      chain.submit (rgb ? kernels::waveform_rgb : kernels::waveform_lab,
                    region, table);
    }
  else if (middle_gray != DT_COLORSPACE_NONE)
    {
      const auto &m = working_profile (middle_gray).to_xyz;
      chain.submit (kernels::histogram_grey, region, m[0], m[1], m[2], m[3],
                    m[4], m[5], m[6], m[7], m[8], table);
    }
  else
    chain.submit (rgb ? kernels::histogram_rgb : kernels::histogram_lab,
                  region, table);
  chain.read_host (table);
  return { columns, { table, table->data () } };
}

scope_counts
input_histogram (device_chain &chain, const image_buffer &pixels,
                 dt_colorspaces_color_profile_type_t middle_gray)
{
  return _scope (chain, pixels, false, middle_gray);
}

static measured_range
_range (device_chain &chain, const image_buffer &region,
        rgb_range_source source, dt_colorspaces_color_profile_type_t working)
{
  const auto table = chain.array<float> ({ 2 });
  using enum rgb_range_source;
  if (source == all || source >= red)
    {
      const int first = source == all ? 0 : int (source) - int (red);
      chain.submit (kernels::rgblevels_measure, region, first,
                    source == all ? 3 : 1, table);
    }
  else
    {
      const auto &m = working_profile (working).to_xyz;
      chain.submit (kernels::rgblevels_measure_norm, region, int (source),
                    m[1], m[4], m[7], table);
    }
  chain.read_host (table);
  const float low = (*table) (0), high = (*table) (1);
  if (low <= high && std::isfinite (low) && std::isfinite (high))
    return { std::pair{ low, high } };
  return {};
}

observation
measure (device_chain &chain, const image_buffer &pixels,
         const measurement_request &request,
         dt_colorspaces_color_profile_type_t working)
{
  if (request.kind == measurement_kind::range)
    {
      if (pixels.format ().model != color_model::rgb)
        throw std::invalid_argument ("range measurement requires working RGB");
      auto measured = request;
      const auto region
          = request.region == pixel_rect{}
                ? std::optional{ pixels.bounds () }
                : intersection (pixels.bounds (), request.region);
      measured.region = region.value_or (pixel_rect{});
      const auto values
          = region ? _range (chain, window_of (chain, pixels, *region),
                             request.range, working)
                   : measured_range{};
      return { measured, pixels.format (), pixels.grid (), values };
    }
  if (pixels.format ().model != color_model::rgb
      && pixels.format ().model != color_model::lab
      && pixels.format ().model != color_model::xyz)
    throw std::invalid_argument ("measurement requires three color channels");
  if (request.kind == measurement_kind::picker)
    {
      if (request.denoise && !contains (pixels.bounds (), request.region))
        throw std::out_of_range ("window outside image");
      const auto sample
          = request.denoise
                ? invoke_image (chain, request.region, pixels.format (),
                                pixels.grid (), kernels::picker_blur, pixels)
                : window_of (chain, pixels, request.region);
      return { request, pixels.format (), pixels.grid (),
               _pick (chain, sample, request.space) };
    }
  const auto region = window_of (chain, pixels, request.region);
  return { request, pixels.format (), pixels.grid (),
           _scope (chain, region, request.kind == measurement_kind::waveform,
                   DT_COLORSPACE_NONE) };
}
}
