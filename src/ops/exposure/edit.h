/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ops/exposure/settings.h"

#include <optional>

namespace dt
{
struct input_facts;

// what the camera did to the exposure on its own
struct exposure_facts
{
  float camera_bias = 0, highlight_bias = 0;
  bool sensor = false;
  bool automatic = sensor; // new deflicker edits require integer codes
};
exposure_facts camera_exposure (const input_facts &facts);

enum class exposure_field
{
  ev,
  black,
  compensate_bias,
  compensate_highlights,
  deflicker,
  percentile,
  target
};

float exposure_value (const exposure_settings &e, exposure_field field);
exposure_settings default_exposure (bool first, bool scene_raw,
                                    bool monochrome, float baseline);
std::optional<exposure_settings> change_exposure (exposure_settings current,
                                                  exposure_field field,
                                                  float value,
                                                  exposure_facts facts);

// out = (in - black) * scale
struct exposure_transform
{
  float black, scale;
};

float exposure_compensation (const exposure_settings &settings,
                             exposure_facts facts);
exposure_transform resolve_exposure (const exposure_settings &settings,
                                     exposure_facts facts,
                                     std::optional<float> measured_ev = {});
}
