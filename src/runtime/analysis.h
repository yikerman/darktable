/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/decoded_image.h"
#include "ir/request.h"
#include "runtime/lifetime.h"

#include <span>

namespace dt
{
class device_chain;
struct raw_histogram
{
  pixel_rect domain;
  float black, white;
  std::vector<std::uint32_t> counts;
};

// of the active codes. those of a floating sensor put the white level at 65535
raw_histogram analyze_raw (const decoded_image &input);
raw_histogram analyze_raw (const decoded_image &input,
                           const sensor_readout &sensor);
// the correction that brings a percentile of the codes to a level
float deflicker_ev (const raw_histogram &histogram, float percentile,
                    float target);

struct picker_values
{
  std::array<float, 3> mean, minimum, maximum;
};

struct measured_range
{
  std::optional<std::pair<float, float>> limits;
};

struct scope_counts
{
  static constexpr int bins = 256;
  int columns;
  std::shared_ptr<const std::uint32_t[]> counts;
  std::span<const std::uint32_t>
  values () const
  {
    return { counts.get (), std::size_t (columns) * bins * 4 };
  }

  void hold (memory_budget::claim memory);

  // histogram uses one column. waveform columns are relative to the requested
  // region.
  std::uint32_t at (int channel, int bin, int column = 0) const;
};

// a nonempty working profile bins each channel on its neutral L* axis
scope_counts input_histogram (device_chain &chain, const image_buffer &pixels,
                              dt_colorspaces_color_profile_type_t middle_gray
                              = DT_COLORSPACE_NONE);

struct observation
{
  measurement_request request;
  sample_format format;
  sample_grid grid;
  std::variant<picker_values, scope_counts, measured_range> values;
};

// supply the exact stage in the requested space, before any viewport clipping.
// the values are on the host
observation measure (device_chain &chain, const image_buffer &pixels,
                     const measurement_request &request,
                     dt_colorspaces_color_profile_type_t working
                     = DT_COLORSPACE_NONE);
inline void
complete (device_chain &, const observation &)
{
}
}
