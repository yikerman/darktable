/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ir/edit_order.h"
#include <span>

namespace dt
{
// covers everything except the fields of registered operations, which carry
// their own version. increase it when the layout changes and read each older
// layout by testing io.encoding. encoding 1 did not store any version
inline constexpr std::uint32_t edit_encoding = 4;
// before it, the sensor was balanced for the light of the scene, and blending
// had other spaces
inline constexpr std::uint32_t oldest_encoding = 4;

// always writes current versions
std::vector<std::uint8_t> encode_edit (const valid_edit &image);
// any readable version becomes a current edit. stored bytes stay as they are.
// damaged, invalid or unsupported ones throw std::invalid_argument
valid_edit decode_edit (std::span<const std::uint8_t> bytes);
// a fragment is saved as an edit of no original
std::vector<std::uint8_t> encode_fragment (const valid_fragment &parts);
valid_fragment decode_fragment (std::span<const std::uint8_t> bytes);

// some settings of an operation, chosen from complete and valid ones
struct partial_settings
{
  operation_values values;
  std::vector<std::string> keys;
};
std::vector<std::uint8_t> encode_settings (const partial_settings &preset);
partial_settings decode_settings (std::span<const std::uint8_t> bytes);

// the edit that takes the colors says whether they fit
std::vector<std::uint8_t> encode_colors (const color_change &change);
color_change decode_colors (std::span<const std::uint8_t> bytes);
}
