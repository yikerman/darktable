/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/buffer.h"
#include "ir/edit_binding.h"
#include <algorithm>
#include <cmath>

namespace dt
{
class device_chain;

namespace ops
{
struct hazeremoval_settings;

// eight radix histograms and a scan of per-column sums fit beside the
// extrema and the interleaved dark-channel and brightness table
inline constexpr operation_memory haze_analysis_memory{ 6 * sizeof (float),
                                                        10 * 1024,
                                                        2 * sizeof (float) };
// guided-filter moments, transposes and coefficient means
inline constexpr operation_memory haze_application_memory{ 64
                                                           * sizeof (float) };

struct haze_windows
{
  int dark, guide;

  static haze_windows
  at (double scale)
  {
    const auto w = std::min (1., scale);
    return { 2 + int (std::ceil (4 * w)), 3 + int (std::ceil (6 * w)) };
  }
};

inline int
haze_application_reach (double scale)
{
  const auto [dark, guide] = haze_windows::at (scale);
  return 2 * (dark + guide);
}

// RGB ambient light and maximum optical depth, in that order
image_buffer estimate_haze (device_chain &chain, const image_buffer &input);
image_buffer apply_haze (device_chain &chain, const image_buffer &input,
                         const image_buffer &atmosphere,
                         const hazeremoval_settings &params);
}
}
