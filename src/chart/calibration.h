/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <array>
#include <iosfwd>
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
  bool operator==(const patch &) const = default;
};

struct calibration
{
  std::string name, description;
  std::vector<patch> patches;
  // normalized x,y pairs for a piecewise linear L* curve after the checker.
  // empty for raw measurements. fitted patch targets exclude this curve
  std::vector<float> tone{};
  bool operator==(const calibration &) const = default;
};

calibration read_csv(std::istream &stream);
void write_csv(std::ostream &stream, const calibration &value);
calibration fit(const calibration &raw, std::size_t max_patches);

// contiguous Lab anchors followed by three rows of radial and affine coefficients
std::vector<float> checker_table(std::span<const patch> patches);

struct difference
{
  float cie76, cie2000;
  std::array<float, 3> rgb;
};

std::vector<difference> differences(const calibration &raw, const calibration *correction = nullptr);
}
