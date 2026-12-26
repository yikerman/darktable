/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/decoded_image.h"
#include "runtime/box.h"

namespace dt::ops
{
inline box_filter
soften_blur (const operation_frame &frame)
{
  // cropping does not change the radius chosen for the original
  const auto original = frame.facts->full;
  return { int (
      .01f * std::hypot (float (original.width), float (original.height))) };
}
}
