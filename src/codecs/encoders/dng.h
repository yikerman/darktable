/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/decoded_image.h"

#include <stop_token>

namespace dt
{
void write_dng (int fd, const input_facts &camera, const image_buffer &mosaic,
                std::stop_token stop = {});
}
