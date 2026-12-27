/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ir/edit_binding.h"
#include "ops/cacorrectrgb/settings.h"

namespace dt::ops
{
struct cacorrectrgb_sampling
{
  double sigma, downsize;
  int width, height;

  cacorrectrgb_sampling (const cacorrectrgb_settings &settings,
                         const operation_frame &frame)
      : sigma (std::max (settings.radius * std::min (frame.scale, 1.), 1.)),
        downsize (std::min (3., sigma)),
        width (std::max (1, int (frame.bounds.width / downsize))),
        height (std::max (1, int (frame.bounds.height / downsize)))
  {
  }
};
}
