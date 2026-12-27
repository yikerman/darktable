/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ops/highlights/process.h"
#include "runtime/mosaic.h"

namespace dt::ops
{
image_buffer highlight_segments (device_chain &, const image_buffer &input,
                                 const image_buffer &opposed,
                                 const mosaic_pattern &, const sensor_levels &,
                                 const highlights_settings &, float clip,
                                 highlight_mask);
}
