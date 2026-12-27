/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <array>
#include <string_view>

namespace dt::ops
{
enum class filmic_curve
{
  hard,
  soft,
  safe
};
enum class filmic_science
{
  v3,
  v4,
  v5,
  v6,
  v7
};
enum class filmic_norm
{
  none,
  maximum,
  luminance,
  power,
  euclidean
};
enum class filmic_noise
{
  uniform,
  gaussian,
  poissonian
};
enum class filmic_pick
{
  gray,
  white,
  black,
  levels
};

struct filmicrgb_settings
{
  static constexpr auto name = "filmicrgb";
  static constexpr auto aliases
      = "tone mapping|curve|view transform|contrast|saturation|highlights";
  float grey_point_source = 18.45f, black_point_source = -8,
        white_point_source = 4, security_factor = 0;
  bool enable_highlight_reconstruction = false;
  float reconstruct_threshold = 0, reconstruct_feather = 3;
  float reconstruct_bloom_vs_details = 100, reconstruct_grey_vs_color = 100,
        reconstruct_structure_vs_texture = 0;
  float contrast = 1, output_power = 4.16831398f, latitude = .01f, balance = 0,
        saturation = 0;
  float black_point_target = .01517634f, grey_point_target = 18.45f,
        white_point_target = 100;
  filmic_science version = filmic_science::v7;
  filmic_norm preserve_color = filmic_norm::power;
  filmic_curve highlights = filmic_curve::hard, shadows = filmic_curve::hard;
  bool custom_grey = false, auto_hardness = true;
  int high_quality_reconstruction = 1;
  float noise_level = .2f;
  filmic_noise noise_distribution = filmic_noise::gaussian;
  bool operator== (const filmicrgb_settings &) const = default;

  float gray () const;
  void changed (std::string_view key, const filmicrgb_settings &before);
  void tune (filmic_pick pick, float gray, float low, float high);
};

struct filmicrgb_view
{
  bool mask = true;
  bool operator== (const filmicrgb_view &) const = default;
};

struct filmic_spline
{
  float slope, intercept, pivot, toe, shoulder, black, white;
  std::array<float, 2> a, b;
  bool clamped;
};
filmic_spline prepare_filmic (const filmicrgb_settings &p);
filmicrgb_settings scene_filmic (float camera_bias);
}
