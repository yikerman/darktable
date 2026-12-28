/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/source.h"
#include "ops/marker.h"

#include <string>
#include <vector>

namespace dt::ops
{
struct watermark_settings
{
  static constexpr auto name = "watermark";
  std::string filename = "darktable.svg", text{}, font = "DejaVu Sans 10";
  std::optional<asset_id> artwork{};
  std::array<float, 3> color{};
  float opacity = 100, rotate = 0, scale = 100;
  overlay_scale scale_base = overlay_scale::image;
  image_axis scale_img = image_axis::longer;
  marker_axis scale_svg = marker_axis::width;
  int alignment = 4;
  float xoffset = 0, yoffset = 0;

  std::shared_ptr<const std::vector<std::uint32_t>> pixels{};
  bool operator== (const watermark_settings &) const = default;
};

struct watermark_template
{
  std::string_view filename, svg;
};
std::span<const watermark_template> watermarks ();
}
