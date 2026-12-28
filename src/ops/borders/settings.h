/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ir/edit_binding.h"

namespace dt::ops
{
enum class border_basis
{
  automatic,
  width,
  height,
  shorter,
  longer
};
enum class border_orientation
{
  automatic,
  portrait,
  landscape
};

struct border_layout
{
  pixel_rect canvas, image;
};

struct borders_settings
{
  static constexpr auto name = "borders";
  static constexpr auto aliases = "borders|enlarge canvas|expand canvas";
  static constexpr float constant_border = -1, image_aspect = 0;

  border_basis basis = border_basis::automatic;
  float size = .1f;
  float aspect = constant_border;
  border_orientation orientation = border_orientation::automatic;
  float horizontal_offset = .5f, vertical_offset = .5f;
  float frame_size = 0, frame_offset = .5f;
  std::array<float, 3> color{ 1, 1, 1 }, frame_color{};

  border_layout layout (pixel_rect input, double scale = 1,
                        std::optional<pixel_rect> native = {}) const;
};
}
