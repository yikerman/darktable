/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/coords.hpp"
#include "ops/vignette/settings.h"

#include <algorithm>

namespace dt::ops
{
inline pixel_point
vignette_center (pixel_rect frame, const vignette_settings &p)
{
  return { .5 * frame.width * (1. + p.center_x),
           .5 * frame.height * (1. + p.center_y) };
}

inline pixel_point
vignette_axes (pixel_rect frame, const vignette_settings &p)
{
  if (p.autoratio)
    return { .5 * frame.width, .5 * frame.height };
  const auto basis = .5 * std::max (frame.width, frame.height);
  return { basis * std::min (1., double (p.whratio)),
           basis * std::min (1., 2. - p.whratio) };
}
}
