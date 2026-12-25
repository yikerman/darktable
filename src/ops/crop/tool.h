/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ops/crop/settings.h"

#include <string_view>

// changes of a crop in samples of its input frame. each takes the crop at the
// start of an interaction, so a result depends on where the pointer is and not
// on how it got there. a crop stays inside the input and has at least one
// sample. a proportion of small numbers is exact, other ones are met to the
// nearest sample
namespace dt
{
// -1 holds the left or top edge, 1 the right or bottom one. zeros hold the
// whole crop
struct crop_handle
{
  int x = 0, y = 0;
  bool operator== (const crop_handle &) const = default;
};

// the handle under a pointer relative to the crop's top left corner. all in
// one unit. a crop of the whole input cannot move, so its edges fill most of
// it
std::optional<crop_handle> crop_handle_at (pixel_point pointer, double width,
                                           double height, double border,
                                           bool whole);

pixel_rect move_crop (pixel_rect input, pixel_rect area, double dx, double dy);

// opposite edges stay in place. with a ratio, an edge without its neighbors
// keeps the crop centered along the edge
pixel_rect resize_crop (pixel_rect input, pixel_rect area, crop_handle handle,
                        double dx, double dy, std::optional<proportion> ratio);

// keep the center and the proportion
pixel_rect scale_crop (pixel_rect input, pixel_rect area, crop_handle handle,
                       double dx, double dy, std::optional<proportion> ratio);

// take a proportion, keeping the center and the size relative to the largest
// crop of the same proportion. returning to a former proportion restores the
// crop
pixel_rect fit_crop (pixel_rect input, pixel_rect area,
                     std::optional<proportion> ratio);

std::optional<proportion> crop_ratio (const crop_settings &crop,
                                      pixel_rect original);

// a choice starts with its long side along that of the input
crop_settings choose_aspect (crop_settings crop, crop_aspect aspect,
                             proportion ratio, pixel_rect input,
                             pixel_rect original);
crop_settings turn_aspect (crop_settings crop, pixel_rect input,
                           pixel_rect original);

proportion reduced (proportion ratio);
// "3:2", "2.39/1" or "1.85", with a decimal point or comma
std::optional<proportion> parse_proportion (std::string_view text);
}
