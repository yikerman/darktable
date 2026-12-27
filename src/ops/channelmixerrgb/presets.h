/*
    This file is part of darktable,
    Copyright (C) 2020-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ops/channelmixerrgb/prepare.h"

#include <map>
#include <string>
#include <vector>

namespace dt::ops::calibration
{
struct camera_preset
{
  std::string name;
  std::map<int, triple> neutral;
  triple at (int tuning) const;
};

std::vector<camera_preset> camera_presets (const std::string &make,
                                           const std::string &model);
}
