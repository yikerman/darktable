/*
    This file is part of darktable,
    Copyright (C) 2020-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ops/channelmixerrgb/settings.h"
#include "runtime/matrix.h"
#include "runtime/point.h"

namespace dt::ops::calibration
{
using triple = std::array<float, 3>;

struct transform
{
  cmsMAT3 from_xyz, to_xyz, mix;
  triple white, illuminant;
  float power;
};

transform prepare (const channelmixerrgb_settings &p,
                   const working_matrices &working);
}
