/*
    This file is part of darktable,
    Copyright (C) 2020-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ops/channelmixerrgb/checker.h"

#include <functional>
#include <optional>

namespace dt::ops::calibration
{
// attached to the panel root. the host reduces the input for a profile
// or the output for validation, and only returns accepted preview readings
struct checker_host
{
  std::function<void (const checker_request &,
                      std::function<void (checker_reading)>)>
      request;
  // accepted camera XYZ (Y = 1), or no usable light for this edit
  std::function<void (std::optional<triple>)> illuminant;
  std::function<void ()> invalidate;
};
}
