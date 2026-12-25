/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

namespace dt::ops
{
enum class scene_illuminant
{
  as_shot, // from the neutral that the camera recorded
  custom
};

// adapts the light of the scene to the white of the working space
struct channelmixerrgb_settings
{
  static constexpr auto name = "channelmixerrgb";
  scene_illuminant illuminant = scene_illuminant::as_shot;
  float x = .3457f, y = .3585f; // CIE 1931 chromaticity of the custom one
  bool operator== (const channelmixerrgb_settings &) const = default;
};
}

namespace dt
{
using ops::channelmixerrgb_settings;
using ops::scene_illuminant;
}
