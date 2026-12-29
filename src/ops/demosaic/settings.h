/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/input_kind.h"
#include <cstdint>
#include <optional>

namespace dt
{
struct input_facts;

namespace ops
{
enum class reconstruction
{
  ppg,
  amaze,
  vng4,
  rcd,
  lmmse,
  rcd_dual,
  amaze_dual,
  vng,
  markesteijn,
  markesteijn3,
  fdc,
  markesteijn_dual,
  monochrome,
  photosites
};

enum class green_match
{
  none,
  local,
  full,
  both
};

enum class demosaic_mask
{
  dual,
  contrast,
  radius
};

struct demosaic_view
{
  demosaic_mask mask;
};

struct demosaic_settings
{
  static constexpr auto name = "demosaic";
  reconstruction method = reconstruction::ppg;
  green_match greens = green_match::none;
  float median = 0, dual_threshold = .2f;
  std::int32_t smooth = 0, refine = 1, fdc_iso = 1600;
  bool sharpen = false;
  float radius = .5f, sensitivity = .4f, boost = 0, center = 0;
  std::int32_t iterations = 8;
  bool gain_map = true;
  // what the settings leave to be measured in the complete sensor. no part of
  // the edit, demosaic_resolve() adds it
  struct measurement
  {
    float radius, sensitivity;        // in effect
    std::optional<float> green_ratio{}; // empty if the sensor has none
    bool operator== (const measurement &) const = default;
  };
  std::optional<measurement> measured{};
  bool operator== (const demosaic_settings &) const = default;

  bool
  dual () const
  {
    return method == reconstruction::rcd_dual
           || method == reconstruction::amaze_dual
           || method == reconstruction::markesteijn_dual;
  }

  bool
  passthrough () const
  {
    return method == reconstruction::monochrome
           || method == reconstruction::photosites;
  }

  bool
  supports_capture (input_kind kind) const
  {
    return kind == input_kind::monochrome
           || (kind != input_kind::four_color && !passthrough ());
  }

  bool
  supports (demosaic_mask mask, input_kind kind) const
  {
    return mask == demosaic_mask::dual ? dual ()
                                       : sharpen && supports_capture (kind);
  }

  bool
  full_greens () const
  {
    return greens == green_match::full || greens == green_match::both;
  }

  bool
  automatic_radius () const
  {
    return sharpen && radius == 0;
  }

  // whether something is still to be measured in the complete sensor
  bool
  measures (input_kind kind, bool monitor_codes = false) const
  {
    return supports_capture (kind) && !measured
           && ((!monitor_codes && full_greens ()) || automatic_radius ());
  }

  bool valid (input_kind input) const;
};

demosaic_settings default_demosaic (input_kind input);
float capture_sensitivity (const input_facts &facts);
}

using ops::capture_sensitivity;
using ops::default_demosaic;
using ops::demosaic_settings;
using ops::green_match;
using ops::reconstruction;
}
