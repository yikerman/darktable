/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "develop/render/coverage.h"

namespace dt
{
image_buffer draw_shape(const mask &shape, pixel_rect domain, const image_buffer &input, device_chain *chain);
std::size_t stroke_vertices(const stroke &s, pixel_rect domain);
}
