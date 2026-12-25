/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ops/colorchecker/patches.h"

#include <iosfwd>

namespace dt::chart
{
struct calibration
{
  std::string name, description;
  std::vector<patch> patches;
  // the nodes of an rgb curve after the checker that keeps colors by their
  // luminance: pairs of linear luminance, from black to white. empty for raw
  // measurements. fitted patch targets exclude this curve
  std::vector<float> tone{};
  bool operator== (const calibration &) const = default;
};

calibration read_csv (std::istream &stream);
void write_csv (std::ostream &stream, const calibration &value);
calibration fit (const calibration &raw, std::size_t max_patches);

struct difference
{
  float cie76, cie2000;
  std::array<float, 3> rgb;
};

std::vector<difference> differences (const calibration &raw,
                                     const calibration *correction = nullptr);
}
