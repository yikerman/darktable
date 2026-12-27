/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ops/highlights/settings.h"
#include "runtime/operation.h"

namespace dt::ops
{
// input is the reconstructed picture before blending. the raster needs
// four more samples of that picture on each side
image_buffer highlights_raster (device_chain &, const image_buffer &,
                                const highlights_settings &,
                                const operation_context &);
}
