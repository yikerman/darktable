/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/focus.h"

#include "dt_hl_focus_clusters_cpu.h"
#include "dt_hl_focus_detail_cpu.h"
#include "dt_hl_focus_luma_cpu.h"
#include "dt_hl_focus_peak_cpu.h"
#include "dt_hl_toneequal_guided_cpu.h"

#include <HalideBuffer.h>
#include <cmath>
#include <stdexcept>

namespace dt
{
static void
_check (int result)
{
  if (result)
    throw std::runtime_error ("focus analysis failed");
}

image_buffer
focus_peaking (const image_buffer &rgb, bool monitor_codes)
{
  using Halide::Runtime::Buffer;
  const auto area = rgb.bounds ();
  if (area.width <= 4 || area.height <= 4)
    return rgb;

  const auto mask = [&] ()
    {
      return image_buffer::allocate (
          area, { color_model::none, channel_role::coverage }, rgb.grid ());
    };
  auto first = mask (), second = mask ();
  // both surfaces use the same unquantized quarter-size model
  const auto smooth = [&]
    {
      const int w = area.width / 4, h = area.height / 4;
      auto a = Buffer<float, 3>::make_interleaved (w, h, 1);
      auto b = Buffer<float, 3>::make_interleaved (w, h, 1);
      const auto step = [&] (halide_buffer_t *input, halide_buffer_t *base,
                             halide_buffer_t *output)
        {
          _check (dt_hl_toneequal_guided_cpu (input, base, w, h, 3, 1e-5f, 0,
                                              0, output));
        };
      step (first.raw (), first.raw (), a.raw_buffer ());
      step (a.raw_buffer (), a.raw_buffer (), b.raw_buffer ());
      step (b.raw_buffer (), b.raw_buffer (), a.raw_buffer ());
      step (a.raw_buffer (), first.raw (), second.raw ());
      std::swap (first, second);
    };
  _check (dt_hl_focus_luma_cpu (rgb.raw (), monitor_codes, first.raw ()));
  smooth ();
  Buffer<float, 1> thresholds (3);
  _check (dt_hl_focus_detail_cpu (first.raw (), second.raw (),
                                  thresholds.raw_buffer ()));
  std::swap (first, second);
  smooth ();
  auto output = image_buffer::allocate (area, rgb.format (), rgb.grid ());
  _check (dt_hl_focus_peak_cpu (rgb.raw (), first.raw (),
                                thresholds.raw_buffer (), output.raw ()));
  return output;
}

std::vector<focus_region>
detect_focus (const image_buffer &rgb, bool monitor_codes)
{
  const auto area = rgb.bounds ();
  Halide::Runtime::Buffer<float, 3> sums (25, 6, 2);
  _check (dt_hl_focus_clusters_cpu (rgb.raw (), monitor_codes,
                                    sums.raw_buffer ()));
  std::vector<focus_region> regions;
  for (int pass = 0; pass < 2 && regions.empty (); ++pass)
    for (int k = 0; k < 25; ++k)
      {
        const double n = sums (k, 0, pass);
        if (n * (pass == 0 ? 4 : 6)
            <= double (area.width) * area.height / 2500.)
          continue;
        const double x = sums (k, 1, pass) / n, y = sums (k, 2, pass) / n;
        const auto radius = [&] (int moment, double mean)
          {
            return std::sqrt (
                std::max (0., sums (k, moment, pass) / n - mean * mean));
          };
        regions.push_back (
            { x / area.width, y / area.height, radius (3, x) / area.width,
              radius (4, y) / area.height,
              std::min (1., sums (k, 5, pass) / n / 10. - 1.), pass != 0 });
      }
  return regions;
}
}
