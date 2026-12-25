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
struct decoded_image;

// what the camera did to the exposure on its own
struct exposure_facts
{
  float camera_bias = 0, highlight_bias = 0;
  bool raw_histogram = false; // whether the sensor's codes can be measured
};
exposure_facts camera_exposure (const input_facts &facts);
exposure_facts camera_exposure (const decoded_image &image);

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

struct exposure_transform
{
  float black, scale;
};

// automatic exposure takes the correction that was measured in the original
exposure_transform resolve_exposure (const exposure_settings &settings,
                                     exposure_facts facts,
                                     std::optional<float> measured_ev = {});
}
