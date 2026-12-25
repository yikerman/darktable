/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/buffer.h"
#include "core/color_types.h"

#include <array>

namespace dt
{
class device_chain;
// XYZ D50, with each input's three contributions adjacent as in
// kernels/color.h
struct working_matrices
{
  std::array<float, 9> to_xyz, from_xyz;
};

const working_matrices &
working_profile (dt_colorspaces_color_profile_type_t working);

// preserve the grid and fourth lane, whether alpha or padding
image_buffer apply_matrix (const image_buffer &rgb,
                           const std::array<float, 9> &columns,
                           device_chain *chain = nullptr);
image_buffer rgb_to_lab (const image_buffer &rgb,
                         dt_colorspaces_color_profile_type_t working,
                         device_chain *chain = nullptr);
image_buffer lab_to_rgb (const image_buffer &lab,
                         dt_colorspaces_color_profile_type_t working,
                         device_chain *chain = nullptr);
}
