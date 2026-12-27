/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ir/request.h"
#include "ops/dither/settings.h"
#include "runtime/operation.h"

namespace dt::ops
{
// input is output-profile RGB, before integer packing or CMYK separation.
// diffusion uses the complete buffer, except for images smaller than 3x3.
image_buffer dither_output (device_chain &chain, const image_buffer &input,
                            const dither_settings &settings,
                            const operation_frame &frame,
                            const render_options &options);
}
