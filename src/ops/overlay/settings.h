/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ir/edit_binding.h"

namespace dt::ops
{
struct overlay_settings
{
  static constexpr auto name = "overlay";
  layer_source layer{};
  bool operator== (const overlay_settings &) const = default;
};
}

namespace dt
{
using ops::overlay_settings;
}
