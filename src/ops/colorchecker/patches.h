/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <array>
#include <span>
#include <string>
#include <vector>

namespace dt::chart
{
using lab = std::array<float, 3>;

struct patch
{
  std::string name;
  lab source, reference;
  bool operator== (const patch &) const = default;
};

inline constexpr int max_anchors = 49;

// contiguous Lab anchors followed by three rows of radial and affine
// coefficients
std::vector<float> checker_table (std::span<const patch> patches);
}
