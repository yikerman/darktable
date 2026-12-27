/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/coords.hpp"
#include <array>
#include <optional>

namespace dt
{
struct input_facts;

namespace ops
{
struct raw_levels
{
  static constexpr float max_code = 65535;
  // absolute sensor parity, independent of the CFA colors and active origin
  std::array<float, 4> black{};
  float white = max_code;

  float effective_white () const;
  bool operator== (const raw_levels &) const = default;
};

struct rawprepare_settings
{
  static constexpr auto name = "rawprepare";
  // in place of those from the camera matrix, for a sensor that has none or
  // that sees other light. without a matrix, balanced samples count as
  // working rgb
  std::optional<std::array<float, 4>> reference_gains{};
  std::optional<raw_levels> levels{};
  std::optional<std::array<int, 4>> borders{};
  bool flat_field = false;

  pixel_rect active (const input_facts &facts) const;

  raw_levels sensor_levels (const input_facts &facts) const;
  bool operator== (const rawprepare_settings &) const = default;
};

std::array<float, 4> sensor_gains (const rawprepare_settings &p,
                                   const input_facts &facts);
}

using ops::rawprepare_settings;
using ops::sensor_gains;
}
