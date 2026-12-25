/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/analysis.h"

#include "runtime/spatial.h"

#include "dt_hl_histogram_raw_cpu.h"
#include "dt_hl_histogram_raw_float_cpu.h"
#include "dt_hl_raw_quantile_cpu.h"
#include "kernels/histogram_lab.h"
#include "kernels/histogram_rgb.h"
#include "kernels/picker_summary.h"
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
  if (!facts.mosaic () || facts.quality != decode_quality::full)
    throw std::invalid_argument ("the histogram needs the full sensor");

  constexpr int bins = 65536;
  std::vector<std::uint32_t> counts (bins);
  Buffer<std::uint32_t, 2> output (counts.data (), 1, bins);
  const auto &b = facts.black;
  float black = (b[0] + b[1] + b[2] + b[3]) * .25f, white = facts.white;
  int error = 0;
  if (input.integer_mosaic ())
    {
      const auto active = input.raw ().crop (facts.active);
      error = dt_hl_histogram_raw_cpu (active.raw (), output.raw_buffer ());
    }
  else
    {
      const auto active
          = std::get<image_buffer> (input.pixels).crop (facts.active);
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
  return { facts.active, black, white, std::move (counts) };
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

std::uint32_t
scope_counts::at (int channel, int bin, int column) const
{
  if (channel < 0 || channel >= 3 || bin < 0 || bin >= bins || column < 0
      || column >= columns)
    throw std::out_of_range ("invalid scope coordinate");
  return counts[(column * bins + bin) * 4 + channel];
}

static picker_values
_pick (device_chain &chain, const image_buffer &region)
{
  const auto r = region.bounds ();
  const auto table = chain.array<float> ({ 3, 3 });
  chain.submit (kernels::picker_summary, region, r.x, r.width, table);
  chain.read_host (table);
  const auto &out = *table;
  return { { out (0, 0), out (1, 0), out (2, 0) },
           { out (0, 1), out (1, 1), out (2, 1) },
           { out (0, 2), out (1, 2), out (2, 2) } };
}

static scope_counts
_scope (device_chain &chain, const image_buffer &region, bool waveform)
{
  const bool rgb = region.format ().model == color_model::rgb;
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
  else
    chain.submit (rgb ? kernels::histogram_rgb : kernels::histogram_lab,
                  region, table);
  chain.read_host (table);
  return { columns, { table, table->data () } };
}

observation
measure (device_chain &chain, const image_buffer &pixels,
         const measurement_request &request)
{
  if (pixels.format ().model != color_model::rgb
      && pixels.format ().model != color_model::lab)
    throw std::invalid_argument ("measurement requires RGB or Lab samples");
  const auto region = window_of (chain, pixels, request.region);
  if (request.kind == measurement_kind::picker)
    return { request, pixels.format (), pixels.grid (),
             _pick (chain, region) };
  return { request, pixels.format (), pixels.grid (),
           _scope (chain, region,
                   request.kind == measurement_kind::waveform) };
}
}
