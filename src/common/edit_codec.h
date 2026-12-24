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
// invalid or unsupported edits throw std::invalid_argument before publication
std::vector<std::uint8_t> encode_edit(const edit &image);
edit decode_edit(std::span<const std::uint8_t> bytes);
}
