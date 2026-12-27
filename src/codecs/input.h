/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/decoded_image.h"

namespace dt
{
struct working_matrices;
const working_matrices &cicp_xyz ();

pinned_asset builtin_icc (dt_colorspaces_color_profile_type_t type);
pinned_asset linear_icc (dt_colorspaces_color_profile_type_t working);
// the columns to XYZ D50 of a profile without curves or tables. nothing for
// another one
std::optional<std::array<float, 9>>
linear_primaries (const pinned_asset &profile);
// a cmsHTRANSFORM for straight RGBA floats, between two RGB profiles. several
// threads can use it
std::shared_ptr<void> rgb_transform (const pinned_asset &from,
                                     const pinned_asset &to);
// finite samples, like those of a decoder
image_buffer transformed (const std::shared_ptr<void> &transform,
                          const image_buffer &rgba);
// whether the edit can read this original with such a profile, an ICC or, for
// a sensor, a DCP file. throws std::invalid_argument with the reason if not
void check_input_profile (const pinned_asset &profile,
                          const input_facts &facts);
// what an ICC or a DCP file calls itself. empty for one that cannot be used
std::string profile_name (const pinned_asset &profile);

// how the samples of a file become working rgb. those of a sensor keep their
// own color until demosaic
struct decode_color
{
  dt_colorspaces_color_profile_type_t working = default_working;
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

// a camera preview belongs to the original even after a crop or rotation
std::optional<decoded_image>
embedded_preview (const pinned_source &source, const input_facts &original,
                  const decode_admission &admit = {});
}
