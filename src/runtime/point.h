/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/buffer.h"
#include "core/color_types.h"

#include <array>
#include <optional>

namespace dt
{
class device_chain;
struct bound_target;
// XYZ D50, with each input's three contributions adjacent as in
// kernels/color.h
struct working_matrices
{
  std::array<float, 9> to_xyz, from_xyz;
};

const working_matrices &
working_profile (dt_colorspaces_color_profile_type_t working);

// the linear space with the primaries of a gamut
const working_matrices &gamut_profile (color_gamut gamut);

// built-in linear primaries of an output encoding
const working_matrices &
output_primaries (dt_colorspaces_color_profile_type_t type);
// a separation uses its linear RGB intermediate. no matrix for a LUT profile
std::optional<working_matrices>
delivery_primaries (const bound_target &target);

// the columns from one linear space to another
std::array<float, 9> matrix_between (const working_matrices &from,
                                     const working_matrices &to);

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
