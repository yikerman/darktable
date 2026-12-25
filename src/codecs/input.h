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
// the columns to XYZ D50 of a profile without curves, or an exception
std::array<float, 9> linear_primaries (const pinned_asset &profile);

// how the samples of a file become working rgb. those of a sensor keep their
// own color until demosaic
struct decode_color
{
  dt_colorspaces_color_profile_type_t working = DT_COLORSPACE_LIN_REC709;
  assigned_profile assigned{};

  decode_color () = default;
  decode_color (dt_colorspaces_color_profile_type_t working,
                assigned_profile assigned = {})
      : working (working), assigned (std::move (assigned))
  {
  }
};

// untagged float TIFF uses linear Rec.709, untagged integer RGB uses sRGB
decoded_image decode_source (const pinned_source &source,
                             decode_quality quality = decode_quality::full,
                             const decode_color &color = {},
                             const decode_admission &admit = {});
}
