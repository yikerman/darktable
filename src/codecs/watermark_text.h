/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/source.h"
#include "core/variables.h"

#include <array>
#include <string>
#include <string_view>

namespace dt
{
pinned_asset expand_watermark_svg (const pinned_asset &svg,
                                   std::string_view text,
                                   const std::string &font,
                                   std::array<float, 3> color,
                                   output_variables variables);
}
