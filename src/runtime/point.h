/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/bound_target.h"
#include "core/buffer.h"

#include <array>
#include <optional>

namespace dt
{
class device_chain;
// a separation uses its linear RGB intermediate. no matrix for a LUT profile
std::optional<working_matrices>
delivery_primaries (const bound_target &target);

// preserve the grid and fourth lane, whether alpha or padding
image_buffer apply_matrix (device_chain &chain, const image_buffer &rgb,
                           const std::array<float, 9> &columns);
// between two working spaces
image_buffer change_space (device_chain &chain, const image_buffer &rgb,
                           dt_colorspaces_color_profile_type_t from,
                           dt_colorspaces_color_profile_type_t to);
// moves colors outside of the gamut to its edge, however bright they are
image_buffer clip_gamut (device_chain &chain, const image_buffer &rgb,
                         color_gamut gamut,
                         dt_colorspaces_color_profile_type_t working);
image_buffer rgb_to_lab (device_chain &chain, const image_buffer &rgb,
                         dt_colorspaces_color_profile_type_t working);
image_buffer lab_to_rgb (device_chain &chain, const image_buffer &lab,
                         dt_colorspaces_color_profile_type_t working);
}
