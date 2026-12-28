/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/buffer.h"
#include <optional>

namespace dt::ops
{
struct hazeremoval_settings
{
  static constexpr auto name = "hazeremoval";
  static constexpr auto aliases = "dehaze|defog|smoke|smog";
  float strength = .2f, distance = .2f;
  std::optional<image_buffer> atmosphere{};
};
}
