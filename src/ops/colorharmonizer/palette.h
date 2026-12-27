/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/buffer.h"
#include "core/color_types.h"
#include "ops/colorharmonizer/settings.h"

#include <variant>

namespace dt
{
class device_chain;
}

namespace dt::ops
{
// guide angles are RYB turns, in display order. saved node angles are UCS
// turns
struct harmony_nodes
{
  std::array<float, 4> hue;
  int count;
};

struct wheel_rule
{
  harmony_rule rule; // predefined
  int rotation;      // degrees, [0, 360)
  bool operator== (const wheel_rule &) const = default;
};

struct wheel_nodes
{
  harmony_nodes nodes;
};

using harmony_guide = std::variant<std::monostate, wheel_rule, wheel_nodes>;
using harmony_histogram = std::array<float, 360>;

harmony_nodes sector_angles (wheel_rule rule);
harmony_nodes palette_nodes (const colorharmonizer_settings &p);
harmony_guide harmony_to_guide (const colorharmonizer_settings &p);
void import_harmony (colorharmonizer_settings &p, const harmony_guide &guide);
void enter_custom (colorharmonizer_settings &p, const harmony_guide &guide);
float harmony_to_ryb (float ucs);
float harmony_to_ucs (float ryb);
std::array<std::array<float, 3>, 3> harmony_colors (float ucs);
float harmony_picked_hue (const std::array<float, 3> &rgb,
                          dt_colorspaces_color_profile_type_t working);
harmony_histogram
measure_harmony (device_chain &chain, const image_buffer &input,
                 dt_colorspaces_color_profile_type_t working);
void detect_harmony (colorharmonizer_settings &p, harmony_histogram histo);
}
