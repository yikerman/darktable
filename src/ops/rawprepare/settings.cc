/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/rawprepare/settings.h"
#include "core/decoded_image.h"
#include "ir/operation_definition.hpp"

#include <algorithm>
#include <stdexcept>

namespace dt::ops
{
static frame_change
_geometry (const rawprepare_settings &, const operation_frame &frame)
{
  return { .bounds = tag<space::output> (frame.facts->active),
           .forward
           = [] (point_in<space::input> p) { return tag<space::output> (p); },
           .reverse = [] (point_in<space::output> p)
             { return tag<space::input> (p); } };
}

static input_area
_needs (const rawprepare_settings &, const operation_frame &,
        output_area window)
{
  return next (window);
}

std::array<float, 4>
sensor_gains (const rawprepare_settings &p, const input_facts &facts)
{
  if (p.reference_gains)
    return *p.reference_gains;
  std::array<float, 4> gains{ 1, 1, 1, 1 };
  if (!facts.traits ().color_sensor ())
    return gains;
  const auto &matrix = present (facts.xyz_to_camera);
  // what each color of the sensor gives for D65
  const auto response = [] (const float *row)
    {
      return (row[0] * DT_D65_X + row[1] * DT_D65_Y
              + row[2] * (1 - DT_D65_X - DT_D65_Y))
             / DT_D65_Y;
    };
  const auto green = response (matrix.data () + 3);
  for (int i = 0; i < (facts.fourth ? 4 : 3); ++i)
    {
      const auto own = response (i < 3 ? matrix.data () + 3 * i
                                       : facts.fourth->xyz.data ());
      if (!(green > 0 && own > 0))
        throw std::invalid_argument ("invalid camera matrix");
      gains[i] = float (green / own);
    }
  return gains;
}

static std::optional<rawprepare_settings>
_initial (const input_facts &facts)
{
  if (!facts.mosaic ())
    return {};
  rawprepare_settings p;
  if (facts.traits ().color == sensor_color::unknown)
    {
      auto &gains
          = p.reference_gains.emplace (std::array{ 1.f, 1.f, 1.f, 1.f });
      if (const auto &neutral = facts.as_shot_neutral)
        for (int i = 0; i < 3; ++i)
          gains[i] = (*neutral)[1] / (*neutral)[i];
    }
  return p;
}

static const char *
_lacks (const rawprepare_settings &p, const input_traits &original)
{
  if (p.reference_gains)
    return original.color_sensor () ? nullptr : N_ ("a color sensor");
  return original.color == sensor_color::unknown ? N_ ("a camera matrix")
                                                 : nullptr;
}

static bool
_valid (const rawprepare_settings &p)
{
  return !p.reference_gains
         || std::ranges::all_of (*p.reference_gains, [] (float gain)
                                   { return gain >= 1e-6f && gain <= 1e6f; });
}

static sensor_levels
_saturation (const rawprepare_settings &p, const operation_frame &frame,
             const sensor_levels &)
{
  return sensor_gains (p, *frame.facts);
}

using s = rawprepare_settings;
static const field<s> _gains{
  .key = "reference_gains",
  .value = { &s::reference_gains,
             [] (const std::optional<std::array<float, 4>> &gains)
               {
                 return gains ? std::vector<float> (gains->begin (),
                                                    gains->end ())
                              : std::vector<float>{};
               },
             [] (const std::vector<float> &saved,
                 std::optional<std::array<float, 4>> &gains)
               {
                 if (saved.empty ())
                   return true;
                 if (saved.size () != 4)
                   return false;
                 std::ranges::copy (saved, gains.emplace ().begin ());
                 return true;
               } },
  .label = "sensor gains"
};

extern const operation_spec rawprepare_spec
    = operation_definition<s>{ .label = "raw black/white point",
                               .model = color_model::none,
                               .fields = { _gains },
                               .needs = _needs,
                               .geometry = _geometry,
                               .valid = _valid,
                               .reads = picture::codes,
                               .gives = picture::mosaic,
                               .order = 1,
                               .initial = _initial,
                               .lacks = _lacks,
                               .saturation = _saturation };
}
