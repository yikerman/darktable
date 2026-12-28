/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/decoded_image.h"
#include "core/source.h"

#include <cstdint>
#include <memory>
#include <vector>

namespace dt
{
// prepare the bitmap on one worker, before queuing a render that uses it
class watermark_art
{
public:
  explicit watermark_art (const pinned_asset &expanded_svg_or_png,
                          const decode_admission &scratch = {});
  ~watermark_art ();
  pixel_rect
  bounds () const
  {
    return extent;
  }

  // origin is the transformed top left, in output coordinates. the words are
  // premultiplied native ARGB32 for the cairo_over kernel
  std::vector<std::uint32_t>
  rasterize (pixel_rect output, float scale, pixel_point origin = {},
             double radians = 0, const decode_admission &retain = {},
             const decode_admission &scratch = {}) const;

private:
  struct image;
  std::unique_ptr<image> data;
  pixel_rect extent;
};
}
