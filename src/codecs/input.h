/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/decoded_image.h"

namespace dt
{
pinned_asset builtin_icc (dt_colorspaces_color_profile_type_t type);
pinned_asset linear_icc (dt_colorspaces_color_profile_type_t working);

// untagged float TIFF uses linear Rec.709, untagged integer RGB uses sRGB
decoded_image decode_source (const pinned_source &source,
                             decode_quality quality = decode_quality::full,
                             dt_colorspaces_color_profile_type_t working
                             = DT_COLORSPACE_LIN_REC709,
                             const decode_admission &admit = {});
}
