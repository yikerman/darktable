/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/color_types.h"
#include <array>
#include <cstdint>

namespace dt::ops
{
std::array<float, 9>
balance_to_lms (dt_colorspaces_color_profile_type_t working);
enum class saturation_formula
{
  jzazbz,
  ucs
};

struct colorbalancergb_settings
{
  static constexpr auto name = "colorbalancergb";
  static constexpr auto aliases
      = "offset power slope|cdl|color "
        "grading|contrast|chroma_highlights|hue|vibrance|saturation";
  float hue_angle = 0.0f;
  float vibrance = 0.0f;
  float contrast = 0.0f;
  float chroma_global = 0.0f;
  float chroma_shadows = 0.0f;
  float chroma_midtones = 0.0f;
  float chroma_highlights = 0.0f;
  float saturation_global = 0.0f;
  float saturation_shadows = 0.0f;
  float saturation_midtones = 0.0f;
  float saturation_highlights = 0.0f;
  float brilliance_global = 0.0f;
  float brilliance_shadows = 0.0f;
  float brilliance_midtones = 0.0f;
  float brilliance_highlights = 0.0f;
  float global_Y = 0.0f;
  float global_H = 0.0f;
  float global_C = 0.0f;
  float shadows_Y = 0.0f;
  float shadows_H = 0.0f;
  float shadows_C = 0.0f;
  float highlights_Y = 0.0f;
  float highlights_H = 0.0f;
  float highlights_C = 0.0f;
  float midtones_Y = 0.0f;
  float midtones_H = 0.0f;
  float midtones_C = 0.0f;
  float shadows_weight = 1.0f;
  float mask_gray_fulcrum = 0.1845f;
  float highlights_weight = 1.0f;
  float white_fulcrum = 0.0f;
  float gray_fulcrum = 0.1845f;

  saturation_formula formula = saturation_formula::ucs;
  std::array<float, 3> mask_parameters () const;
  bool operator== (const colorbalancergb_settings &) const = default;
};

struct colorbalancergb_view
{
  std::int32_t mask = 1, size = 8;
  std::array<float, 3> first{ 1, 1, 1 }, second{ .18f, .18f, .18f };
};
}
