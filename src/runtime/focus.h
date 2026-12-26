/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/buffer.h"

#include <vector>

namespace dt
{
struct focus_region
{
  double x, y, rx, ry; // fractions of the frame
  double intensity;
  bool coarse;
};

image_buffer focus_peaking (const image_buffer &rgb, bool monitor_codes);
std::vector<focus_region> detect_focus (const image_buffer &rgb,
                                        bool monitor_codes);
}
