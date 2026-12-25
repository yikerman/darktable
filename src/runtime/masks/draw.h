/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "runtime/coverage.h"

namespace dt
{
// coverage of one window, drawn for the full domain
image_buffer draw_shape (const drawn_shape &shape, pixel_rect domain,
                         pixel_rect window, sample_grid grid,
                         device_chain *chain);
}
