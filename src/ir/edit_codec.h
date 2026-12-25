/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ir/edit.h"
#include <span>

namespace dt
{
// covers everything except the fields of registered operations, which carry
// their own version. increase it when the layout changes and read each older
// layout by testing io.encoding. encoding 1 did not store any version
inline constexpr std::uint32_t edit_encoding = 3;
// before it, some operations had a layout of their own
inline constexpr std::uint32_t oldest_encoding = 3;

// always writes current versions. invalid or unsupported edits throw
// std::invalid_argument before publication
std::vector<std::uint8_t> encode_edit (const edit &image);
// any readable version becomes a current edit. stored bytes stay as they are
edit decode_edit (std::span<const std::uint8_t> bytes);

// some settings of an operation, chosen from complete ones
struct partial_settings
{
  operation_values values;
  std::vector<std::string> keys;
};
std::vector<std::uint8_t> encode_settings (const partial_settings &preset);
partial_settings decode_settings (std::span<const std::uint8_t> bytes);
}
