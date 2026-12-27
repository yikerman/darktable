/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ops/hotpixels/settings.h"
#include "runtime/operation.h"

namespace dt::ops
{
std::uint32_t hotpixels_count (device_chain &chain, const image_buffer &input,
                               const hotpixels_settings &p,
                               const operation_context &context,
                               output_area window);
}
