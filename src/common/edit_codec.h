/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "develop/edit.h"
#include <span>

namespace dt
{
// covers everything except the fields of registered operations, which carry
// their own version. increase it when the layout changes and read each older
// layout by testing io.encoding. encoding 1 did not store any version
inline constexpr std::uint32_t edit_encoding = 2;

// always writes current versions. invalid or unsupported edits throw
// std::invalid_argument before publication
std::vector<std::uint8_t> encode_edit(const edit &image);
// any earlier version becomes a current edit. stored bytes stay as they are
edit decode_edit(std::span<const std::uint8_t> bytes);
}
