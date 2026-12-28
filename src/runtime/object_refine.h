/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/buffer.h"

#include <stop_token>

namespace dt::masks
{
struct boundary_settings
{
  int iterations = 3;
  float sigma_color = 10;
  float weight = 10;
};

image_buffer refine_boundary (const image_buffer &coverage,
                              const sample_buffer<std::uint8_t> &guide,
                              boundary_settings settings = {},
                              std::stop_token stop = {});
}
