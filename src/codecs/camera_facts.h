/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/metadata.h"
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace dt
{
struct input_facts;

struct camera_field
{
  std::string_view key;
  bool number;
  bool preset_criterion = true;
};

// everything recorded about an original. exposure is in seconds, focal_length
// in mm, focus_distance in m, exposure_bias in EV. width and height are those
// of the photograph as displayed, full_width and full_height of the sensor
// data. kind is raw, standard or hdr
std::span<const camera_field> camera_fields ();
// numbers are plain decimal text without a unit. fact_number is their value in
// C++, photo_metadata.number the same in SQL. never compare the text itself
std::optional<double> fact_number (std::string_view text);
std::string fact_text (float value);
std::string fact_text (double value);

// what the camera wrote. lens and mode names are in English in every locale
metadata_fields read_camera (std::span<const std::uint8_t> original,
                             input_facts *facts = nullptr);
void apply_camera_identity (metadata_fields &fields, const input_facts &facts);

// either a text, where * stands for anything and ASCII case is ignored, or a
// range including its bounds
struct fact_condition
{
  std::string key;
  std::optional<std::string> pattern{};
  std::optional<double> low{}, high{};
  bool operator== (const fact_condition &) const = default;
};

// conditions on the same key are alternatives, and every key must hold.
// an unknown fact never holds
bool matches (std::span<const fact_condition> rule,
              const metadata_fields &facts);
}
