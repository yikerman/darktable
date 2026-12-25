/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "codecs/camera_facts.h"

namespace dt::geo
{
metadata_fields read_fields (std::span<const std::uint8_t> bytes);
}
