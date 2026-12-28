/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/coords.hpp"

#include <algorithm>
#include <array>

namespace dt::ops
{
enum class overlay_scale
{
  image,
  longer,
  shorter,
  height,
  advanced
};

enum class image_axis
{
  width,
  height,
  longer,
  shorter
};

enum class marker_axis
{
  width,
  height
};

struct marker_scale
{
  float ratio, xbase, ybase;
};

inline marker_scale
scale_marker (pixel_rect canvas, pixel_rect marker, overlay_scale scale_base,
              image_axis scale_img, marker_axis scale_svg, float scale)
{
  const float iw = canvas.width, ih = canvas.height;
  const float w = marker.width, h = marker.height;
  float xbase = iw, ybase = ih;
  const std::array lengths{ iw, ih, std::max (iw, ih), std::min (iw, ih) };
  float ratio = 1;
  switch (scale_base)
    {
    case overlay_scale::image:
      ratio = w > h ? iw / w : ih / h;
      break;
    case overlay_scale::longer:
    case overlay_scale::shorter:
      xbase = ybase = scale_base == overlay_scale::longer ? std::max (iw, ih)
                                                          : std::min (iw, ih);
      ratio = xbase / std::max (w, h);
      break;
    case overlay_scale::height:
      ratio = ih / h;
      break;
    case overlay_scale::advanced:
      ratio = lengths[std::size_t (scale_img)]
              / (scale_svg == marker_axis::width ? w : h);
      break;
    }
  ratio *= scale / 100.f;
  return { ratio, xbase, ybase };
}
}
