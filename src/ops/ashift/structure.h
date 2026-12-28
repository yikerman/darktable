/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ops/ashift/fit.h"
#include "runtime/device.h"

namespace dt::ops
{
struct ashift_detection
{
  memory_budget::claim retained;
  std::vector<ashift_guide> lines;
};

ashift_detection ashift_structure (device_chain &chain,
                                   const image_buffer &input,
                                   pixel_rect native, bool raw, bool edges,
                                   bool detail, const memory_budget &budget,
                                   std::stop_token stop = {});
}
