/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/buffer.h"
#include "ir/edit.h"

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

image_buffer channel_values (device_chain &chain, const image_buffer &source,
                             mask_channel component,
                             dt_colorspaces_color_profile_type_t working);

int feather_radius (float radius, double scale, pixel_rect frame);
std::optional<image_buffer>
make_coverage (device_chain &chain, const mask &part,
               const image_buffer &input, const image_buffer *candidate,
               const coverage_planes &planes,
               const image_buffer *raster = nullptr,
               std::optional<mask_domain> domain = {});
image_buffer blend_scene (device_chain &chain, const image_buffer &input,
                          const image_buffer &candidate, const instance &item,
                          const coverage_planes &planes);
}
