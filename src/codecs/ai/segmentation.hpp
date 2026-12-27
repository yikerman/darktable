/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "codecs/ai/models.hpp"

namespace dt::ai
{
struct prompt
{
  pixel_point point;
  bool include = true;
  bool operator== (const prompt &) const = default;
};

// image and points are in the coordinate system of the mask producer
image_buffer segment (const inference &network, const image_buffer &image,
                      std::span<const prompt> points,
                      std::stop_token stop = {});
}
