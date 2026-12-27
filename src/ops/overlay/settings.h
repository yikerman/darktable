/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ir/edit_binding.h"

namespace dt::ops
{
enum class overlay_source
{
  image,
  stage,
  current
};

enum class overlay_scale
{
  image,
  longer,
  shorter,
  height,
  advanced
};

enum class image_axis
{
  width,
  height,
  longer,
  shorter
};

enum class marker_axis
{
  width,
  height
};

struct overlay_placement
{
  float scale, xbase, ybase;
  int width, height, taps;
};

struct overlay_settings
{
  static constexpr auto name = "overlay";
  static constexpr auto aliases = "layer|stack|overlay";
  layer_source layer{};
  // an explicit stage in a pilot edit occupied its native pixels at the origin
  overlay_source source = layer == layer_source{} ? overlay_source::image
                                                  : overlay_source::stage;
  float opacity = 100, rotation = 0, scale = 100;
  overlay_scale scale_base = overlay_scale::image;
  image_axis scale_img = image_axis::longer;
  marker_axis scale_svg = marker_axis::width;
  int alignment = source == overlay_source::stage ? 0 : 4;
  float xoffset = 0, yoffset = 0;

  bool operator== (const overlay_settings &) const = default;
  overlay_placement placement (const operation_frame &frame,
                               pixel_rect marker) const;
};
}

namespace dt
{
using ops::overlay_settings;
}
