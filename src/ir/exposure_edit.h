/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ir/edit.h"

namespace dt
{
struct exposure_facts
{
  float camera_bias = 0, highlight_bias = 0;
  bool raw_histogram = false;
};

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

float exposure_value (const exposure &e, exposure_field field);
exposure default_exposure (bool first, bool scene_raw, bool monochrome,
                           float baseline);
std::optional<exposure> change_exposure (exposure current,
                                         exposure_field field, float value,
                                         exposure_facts facts);

struct exposure_transform
{
  float black, scale;
};

// automatic mode needs the measured correction for this exact input
std::optional<exposure_transform>
resolve_exposure (const exposure &settings, exposure_facts facts,
                  std::optional<float> measured_ev = {});
}
