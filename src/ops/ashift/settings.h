/*
    This file is part of darktable,
    Copyright (C) 2016-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "codecs/camera_facts.h"
#include "core/grid.h"
#include "ir/edit_binding.h"
#include <array>
#include <expected>

namespace dt::ops
{
enum class ashift_lens
{
  generic,
  specific
};
enum class ashift_crop
{
  off,
  largest,
  original
};

struct ashift_line
{
  float x1 = 0, y1 = 0, x2 = 0, y2 = 0;
  control_space coordinates = control_space::input;
  ashift_line in (control_space to, const control_projection &path) const;
  bool operator== (const ashift_line &) const = default;
};

struct ashift_settings
{
  static constexpr auto name = "ashift";
  static constexpr auto aliases = "rotation|keystone|distortion|crop|reframe";
  // positive angles turn clockwise, as displayed by the control
  float rotation = 0, lensshift_v = 0, lensshift_h = 0, shear = 0;
  float f_length = 28, crop_factor = 1, orthocorr = 100, aspect = 1;
  ashift_lens mode = ashift_lens::generic;
  ashift_crop cropmode = ashift_crop::largest;
  float cl = 0, cr = 1, ct = 0, cb = 1;
  std::vector<ashift_line> lines{};
  std::vector<ashift_line> quad{}; // the two opposite sides
  bool original_axes = true;
  grid_map axes (pixel_rect input, int exif) const;
  bool operator== (const ashift_settings &) const = default;
};

ashift_settings ashift_defaults (const metadata_fields &camera);
ashift_settings ashift_uncropped (ashift_settings p);
bool ashift_valid (const ashift_settings &p, pixel_rect bounds);

struct ashift_warp
{
  using matrix = std::array<double, 9>;
  matrix forward, reverse;
  output_area output;
  double low, high;
  pixel_point center;

  frame_change geometry () const;
};

// a neutral correction has no warp. an invalid one has a reason
std::expected<std::optional<ashift_warp>, const char *>
solve_ashift (const ashift_settings &p, pixel_rect bounds, double scale = 1,
              int exif = 1);

std::optional<ashift_warp> resolve_ashift (const ashift_settings &p,
                                           pixel_rect bounds, double scale = 1,
                                           int exif = 1);
std::optional<ashift_warp> sampled_ashift (const ashift_settings &p,
                                           const operation_frame &frame);
ashift_warp::matrix ashift_matrix (const ashift_settings &p,
                                   pixel_rect bounds);
pixel_point project_ashift (const ashift_warp::matrix &m, pixel_point p);
}
