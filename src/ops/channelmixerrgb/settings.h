/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/color_types.h"

namespace dt::ops
{
enum class scene_illuminant
{
  // from the neutral that the camera recorded. a rendered picture was balanced
  // to its own white, so that is its light and nothing changes. the samples of
  // a monochrome sensor have no color to adapt
  as_shot,
  custom
};

// adapts the light of the scene to D65. sensor samples arrive as if D65 had
// been the light, so its chromaticity changes nothing
struct channelmixerrgb_settings
{
  static constexpr auto name = "channelmixerrgb";
  scene_illuminant illuminant = scene_illuminant::custom;
  float x = DT_D65_X, y = DT_D65_Y; // CIE 1931 chromaticity of the custom one
  bool operator== (const channelmixerrgb_settings &) const = default;
};
}

namespace dt
{
using ops::channelmixerrgb_settings;
using ops::scene_illuminant;
}
