/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/analysis.h"

#include "dt_hl_histogram_lab_cpu.h"
#include "dt_hl_histogram_raw_cpu.h"
#include "dt_hl_histogram_rgb_cpu.h"
#include "dt_hl_picker_summary_cpu.h"
#include "dt_hl_raw_quantile_cpu.h"
#include "dt_hl_waveform_lab_cpu.h"
#include "dt_hl_waveform_rgb_cpu.h"

#include <HalideBuffer.h>
#include <algorithm>
#include <climits>
#include <cmath>
#include <stdexcept>

namespace dt
{
using Halide::Runtime::Buffer;

raw_histogram
analyze_raw (const decoded_image &input)
{
  const auto &facts = input.facts;
  if (!input.integer_mosaic () || facts.quality != decode_quality::full)
    throw std::invalid_argument (
        "deflicker requires the full integer sensor source");

  const auto active = input.raw ().crop (facts.active);
  constexpr int bins = 65536;
  std::vector<std::uint32_t> counts (bins);
  Buffer<std::uint32_t, 2> output (counts.data (), 1, bins);
  if (dt_hl_histogram_raw_cpu (active.raw (), output.raw_buffer ()))
    throw std::runtime_error ("sensor histogram failed");

  // deflicker uses the rounded sensor-wide black level
  // (src/iop/rawprepare.c:849-854)
  const auto &b = facts.black;
  const auto black = std::round ((b[0] + b[1] + b[2] + b[3]) * .25f);
  if (!(black < facts.white))
    throw std::invalid_argument ("invalid deflicker range");
  return { input.source, facts.active, black, facts.white,
           std::move (counts) };
}

float
deflicker_ev (const raw_histogram &h, source_id expected, const exposure &e)
{
  if (h.source != expected)
    throw std::invalid_argument ("histogram belongs to another source");
  if (!(e.percentile >= 0 && e.percentile <= 100))
    throw std::invalid_argument ("invalid percentile");
  // integer ceil preserves the exact cumulative threshold even above 2^24
  // samples
  const auto samples = double (h.domain.width) * h.domain.height;
  const auto rank = std::uint32_t (std::ceil (samples * e.percentile / 100.));
  Buffer<const std::uint32_t, 2> counts (h.counts.data (), 1,
                                         int (h.counts.size ()));
  Buffer<int, 1> code (1);
  if (dt_hl_raw_quantile_cpu (counts.raw_buffer (), rank, code.raw_buffer ()))
    throw std::runtime_error ("deflicker percentile failed");

  // below-black codes remain valid. one sensor code is the lower EV bound.
  return e.target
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
_pick (const image_buffer &region)
{
  const auto r = region.bounds ();
  Buffer<float, 2> out (3, 3);
  if (dt_hl_picker_summary_cpu (region.raw (), r.x, r.width,
                                out.raw_buffer ()))
    throw std::runtime_error ("color picker failed");
  return { { out (0, 0), out (1, 0), out (2, 0) },
           { out (0, 1), out (1, 1), out (2, 1) },
           { out (0, 2), out (1, 2), out (2, 2) } };
}

static scope_counts
_scope (const image_buffer &region, bool waveform)
{
  const bool rgb = region.format ().model == color_model::rgb;
  const int columns = waveform ? region.bounds ().width : 1;
  constexpr int bins = scope_counts::bins;
  constexpr int max_columns = INT_MAX / (4 * bins * sizeof (std::uint32_t));
  if (columns > max_columns)
    throw std::length_error ("scope too wide");
  auto counts
      = std::make_shared_for_overwrite<std::uint32_t[]> (columns * 4 * bins);
  int error;
  if (waveform)
    {
      Buffer<std::uint32_t, 3> out (counts.get (), 4, bins, columns);
      out.set_min (0, 0, region.bounds ().x);
      const auto kernel
          = rgb ? dt_hl_waveform_rgb_cpu : dt_hl_waveform_lab_cpu;
      error = kernel (region.raw (), out.raw_buffer ());
    }
  else
    {
      Buffer<std::uint32_t, 2> out (counts.get (), 4, bins);
      const auto kernel
          = rgb ? dt_hl_histogram_rgb_cpu : dt_hl_histogram_lab_cpu;
      error = kernel (region.raw (), out.raw_buffer ());
    }
  if (error)
    throw std::runtime_error ("scope reduction failed");
  return { columns, std::move (counts) };
}

observation
measure (const image_buffer &pixels, const measurement_request &request)
{
  if (pixels.format ().model != color_model::rgb
      && pixels.format ().model != color_model::lab)
    throw std::invalid_argument ("measurement requires RGB or Lab samples");
  const auto region = pixels.crop (request.region);
  if (request.kind == measurement_kind::picker)
    return { request, pixels.format (), pixels.grid (), _pick (region) };
  return { request, pixels.format (), pixels.grid (),
           _scope (region, request.kind == measurement_kind::waveform) };
}
}
