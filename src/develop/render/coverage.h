/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "develop/edit.h"
#include "develop/render/buffer.h"

namespace dt
{
class device_chain;
// an inactive member contributes nothing to a fold. an active zero plane
// participates like any other plane. every referenced ID must be bound.
using coverage_planes = std::map<mask_id, std::optional<image_buffer>>;

struct mask_domain
{
  pixel_rect bounds;
  dt_colorspaces_color_profile_type_t working;
  const image_buffer *detail = nullptr;
};

int feather_radius(float radius, double scale, pixel_rect frame);
std::optional<image_buffer> make_coverage(const mask &part, const image_buffer &input,
                                          const image_buffer *candidate, const coverage_planes &planes,
                                          const image_buffer *raster = nullptr, device_chain *chain = nullptr,
                                          std::optional<mask_domain> domain = {});
image_buffer blend_scene(const image_buffer &input, const image_buffer &candidate, const instance &item,
                         const coverage_planes &planes, device_chain *chain = nullptr,
                         dt_colorspaces_color_profile_type_t working = DT_COLORSPACE_LIN_REC709);
}
