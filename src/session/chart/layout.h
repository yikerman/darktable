/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/grid.h"
#include "session/chart/calibration.h"

#include <filesystem>
#include <optional>

namespace dt::chart
{
using quad = std::array<pixel_point, 4>;
constexpr quad unit{ { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } } };

struct cell
{
  std::string name;
  pixel_point start, end;
  std::optional<lab> expected{};
};

struct layout
{
  std::vector<cell> cells;
  std::vector<quad> marks;
  pixel_point margin{};
};

layout read_cht (std::istream &source);
std::optional<std::vector<lab>>
try_read_it8 (const std::filesystem::path &path, const layout &chart);
std::vector<lab> read_it8 (const std::filesystem::path &path,
                           const layout &chart);
quad project (const quad &corners, const quad &points);
quad sample_box (const cell &patch, pixel_point margin, double shrink);
image_buffer open_image (const std::filesystem::path &path,
                         bool lab_pfm = false);
std::vector<lab> sample (const layout &chart, const image_buffer &rgb,
                         const quad &corners, double shrink);
}
