/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <array>
#include <optional>

namespace dt
{
struct input_facts;

namespace ops
{
// the black and white levels are facts of the original. the colors of the
// sensor get the gains that make them equal under D65, so that they depend on
// the camera and never on the photograph. the light of the scene is up to
// channelmixerrgb
struct rawprepare_settings
{
  static constexpr auto name = "rawprepare";
  // in place of those from the camera matrix, for a sensor that has none or
  // that sees other light. without a matrix, balanced samples count as
  // working rgb
  std::optional<std::array<float, 4>> reference_gains{};
  bool operator== (const rawprepare_settings &) const = default;
};

std::array<float, 4> sensor_gains (const rawprepare_settings &p,
                                   const input_facts &facts);
}

using ops::rawprepare_settings;
using ops::sensor_gains;
}
