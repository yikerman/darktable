/*
    This file is part of darktable,
    Copyright (C) 2013-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/buffer.h"
#include "runtime/bilateral.h"

#include <array>
#include <stop_token>
#include <vector>

namespace dt::ops
{
struct mapping_cluster
{
  float a, b, sigma_a, sigma_b, weight;
  bool operator== (const mapping_cluster &) const = default;
};

struct mapping_palette
{
  static constexpr int bins = 2048, limit = 5;
  std::array<float, bins> cdf{};
  std::vector<mapping_cluster> clusters{};
  bool operator== (const mapping_palette &) const = default;
};

struct colormapping_settings
{
  static constexpr auto name = "colormapping";
  int n = 3;
  float dominance = 100, equalization = 50;
  mapping_palette source{}, target{};

  bool
  active () const
  {
    return !source.clusters.empty () && !target.clusters.empty ();
  }
  bool
  smooth () const
  {
    return active () && equalization > .1f;
  }
  bool operator== (const colormapping_settings &) const = default;
};

inline bilateral_grid
mapping_grid (const operation_frame &frame)
{
  return { frame, 50.f, 8.f };
}

// the complete native Lab input of the instance, on the host
mapping_palette acquire_palette (const image_buffer &lab, int count,
                                 std::stop_token stop = {});
}
