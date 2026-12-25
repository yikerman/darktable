/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ir/prepare.h"

namespace dt
{
image_buffer apply_overlay (const image_buffer &input, pixel_rect canvas,
                            const image_buffer &layer,
                            dt_colorspaces_color_profile_type_t layer_space,
                            dt_colorspaces_color_profile_type_t working);
}
