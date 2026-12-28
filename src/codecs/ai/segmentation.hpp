/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "codecs/ai/models.hpp"

namespace dt::ai
{
struct prompt
{
  pixel_point point;
  bool include = true;
  bool operator== (const prompt &) const = default;
};

struct refinement
{
  int passes = 2;
  float threshold = .5f;
};

bool selected (const image_buffer &coverage, float threshold);
pinned_asset object_raster (const image_buffer &coverage, pixel_rect native);

class segmentation
{
public:
  segmentation (const inference &network, const image_buffer &image,
                std::stop_token stop = {});
  segmentation (segmentation &&) = default;
  segmentation &operator= (segmentation &&) = default;
  bool matches (const model &network) const;
  void
  clear ()
  {
    previous.clear ();
  }
  pixel_rect
  bounds () const
  {
    return area;
  }
  const sample_buffer<std::uint8_t> &
  guide () const
  {
    return rgb;
  }
  image_buffer select (std::span<const prompt> points, refinement options,
                       std::stop_token stop = {});
  image_buffer decode (std::span<const prompt> points,
                       std::stop_token stop = {});

private:
  struct box_prompt
  {
    pixel_rect region;
    std::size_t position;
  };
  image_buffer predict (std::span<const prompt> points,
                        std::optional<box_prompt> box, bool refine,
                        std::stop_token stop);
  asset_manifest files;
  pixel_rect area;
  bool sam;
  int size;
  float scale;
  session decoder;
  sample_buffer<std::uint8_t> rgb;
  std::vector<tensor> args;
  std::vector<prompt> previous;
};

// image and points are in the coordinate system of the mask producer
image_buffer segment (const inference &network, const image_buffer &image,
                      std::span<const prompt> points,
                      std::stop_token stop = {});
}
