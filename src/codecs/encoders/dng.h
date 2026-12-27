/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "codecs/camera_facts.h"
#include "core/decoded_image.h"

#include <stop_token>

namespace dt
{
void write_dng (int fd, const input_facts &camera,
                const decltype (decoded_image::pixels) &mosaic,
                std::stop_token stop = {},
                const metadata_fields &metadata = {}, bool mark = false);
}
