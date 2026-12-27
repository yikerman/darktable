/*
    This file is part of darktable,
    Copyright (C) 2020-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ops/channelmixerrgb/checker.h"

#include <functional>

namespace dt::ops::calibration
{
// attached to the panel root. the host reduces the input for a profile
// or the output for validation, and only returns accepted preview readings
struct checker_host
{
  std::function<void (const checker_request &,
                      std::function<void (checker_reading)>)>
      request;
};
}
