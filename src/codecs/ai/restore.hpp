/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "codecs/ai/models.hpp"
#include "core/decoded_image.h"

namespace dt::ai
{
struct restoration
{
  int scale = 1;
  float strength = 1;
  bool preserve = true;
  int tile = 512;
  bool operator== (const restoration &) const = default;
};

// RGB samples are linear Rec.709. raw samples have black subtracted,
// saturation at one and absolute sensor coordinates
image_buffer restore (const inference &network, const image_buffer &rgb,
                      const restoration &options = {},
                      std::stop_token stop = {});
// linear RGB is already in the graph's white balance and primaries
image_buffer restore_linear (const inference &network, const image_buffer &rgb,
                             const std::string &stem,
                             const restoration &options = {},
                             std::stop_token stop = {});
image_buffer restore_bayer (const inference &network, const image_buffer &raw,
                            const input_facts &facts,
                            std::array<float, 4> gains,
                            const restoration &options = {},
                            std::stop_token stop = {});
sample_buffer<std::uint16_t> restore_codes (const decoded_image &original,
                                            const image_buffer &restored);
}
