/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ops/denoiseprofile/settings.h"
#include "runtime/operation.h"

namespace dt::ops
{
std::array<float, 3>
denoiseprofile_variance (device_chain &chain, const image_buffer &input,
                         const denoiseprofile_settings &p,
                         const operation_context &context);
}
