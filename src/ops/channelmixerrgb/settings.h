/*
    This file is part of darktable,
    Copyright (C) 2020-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/color_types.h"

#include <array>

namespace dt::ops
{
enum class scene_illuminant
{
  pipeline,
  incandescent,
  daylight,
  equal_energy,
  fluorescent,
  led,
  black_body,
  manual,
  as_shot,
  custom // custom is authored relative to D65 in version 1
};

enum class calibration_space
{
  bradford,
  cat16,
  nonlinear,
  xyz,
  rgb
};

struct channelmixerrgb_settings
{
  static constexpr auto name = "channelmixerrgb";
  static constexpr auto aliases = "channel mixer|white balance|monochrome";
  scene_illuminant illuminant = scene_illuminant::daylight;
  float x = illuminant == scene_illuminant::daylight ? .333f : DT_D65_X,
        y = illuminant == scene_illuminant::daylight ? .333f : DT_D65_Y;
  calibration_space adaptation = calibration_space::cat16;
  float temperature = 5003, tint = 1;
  int fluorescent = 2, led = 4;
  float gamut = illuminant == scene_illuminant::daylight ? 1 : 0;
  bool clip = illuminant == scene_illuminant::daylight;
  std::array<float, 3> red{ 1, 0, 0 }, green{ 0, 1, 0 }, blue{ 0, 0, 1 },
      saturation{}, lightness{}, gray{};
  bool normalize_red = false, normalize_green = false, normalize_blue = false,
       normalize_saturation = false, normalize_lightness = false,
       normalize_gray = false;
  int version = 2;
  std::array<float, 8> checker_box{};
  bool operator== (const channelmixerrgb_settings &) const = default;
};

namespace calibration
{
inline constexpr std::array bradford_cones{
  std::array{ .8951, .2664, -.1614 }, std::array{ -.7502, 1.7135, .0367 },
  std::array{ .0389, -.0685, 1.0296 }
};

struct xy
{
  float x, y;
};
struct polar
{
  float hue, chroma;
};
struct estimate
{
  float temperature;
  scene_illuminant model;
};

xy light (const channelmixerrgb_settings &p);
polar coordinates (xy white);
xy chromaticity (polar control);
estimate correlated_temperature (xy white);
bool adapts (const channelmixerrgb_settings &p);
}
}

namespace dt
{
using ops::channelmixerrgb_settings;
using ops::scene_illuminant;
}
