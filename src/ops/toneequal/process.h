/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ops/toneequal/settings.h"
#include "runtime/operation.h"

namespace dt::ops
{
image_buffer toneequal_guide (device_chain &, const image_buffer &,
                              const toneequal_settings &,
                              const operation_context &);
image_buffer toneequal_apply (device_chain &, const image_buffer &,
                              const image_buffer &guide,
                              const toneequal_settings &,
                              const operation_context &);
toneequal_reading toneequal_histogram (device_chain &,
                                       const image_buffer &guide);
float toneequal_spot (device_chain &, const image_buffer &guide, int x, int y);
}
