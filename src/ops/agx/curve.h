/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once
#include "ops/agx/settings.h"

namespace dt::ops
{
float agx_compensation (float gamma, float pivot);
struct agx_segment
{
  float x, y, scale, power, asymptote;
  bool fallback;
  float coefficient, exponent;
};

struct agx_curve
{
  float gamma, slope, intercept, black, white;
  agx_segment toe, shoulder;
  float headroom, log_min = -1, pivot_x = 0, pivot_y = 0, hdr_toe = -1,
                  hdr_shoulder = -2;
  explicit agx_curve (const agx_settings &p, float peak_ratio = 1);
  float graph (float x) const;
};
}
