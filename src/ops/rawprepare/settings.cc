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
float
raw_levels::effective_white () const
{
  return white > std::ranges::max (black) ? white : max_code;
}

raw_levels
rawprepare_settings::sensor_levels (const input_facts &facts) const
{
  return levels.value_or (raw_levels{ facts.black, facts.white });
}

pixel_rect
rawprepare_settings::active (const input_facts &facts) const
{
  if (!borders)
    return facts.active;
  const auto [left, top, right, bottom] = *borders;
  const pixel_rect area{ left, top, facts.full.width - left - right,
                         facts.full.height - top - bottom };
  area.validate ();
  return area;
}

static frame_change
_geometry (const rawprepare_settings &p, const operation_frame &frame)
{
  if (frame.facts->kind () == input_kind::linear_raw)
    return frame.facts->sensor_geometry (p.active (*frame.facts));
  return { .bounds = tag<space::output> (p.active (*frame.facts)),
           .forward
           = [] (point_in<space::input> p) { return tag<space::output> (p); },
           .reverse = [] (point_in<space::output> p)
             { return tag<space::input> (p); } };
}

static input_area
_needs (const rawprepare_settings &p, const operation_frame &frame,
        output_area window)
{
  if (frame.facts->kind () == input_kind::linear_raw)
    return tag<space::input> (
        grid_map (p.active (*frame.facts), frame.facts->exif_orientation)
            .required (window)
            .value ());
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

static std::optional<initial_settings<rawprepare_settings>>
_initial (const input_facts &facts)
{
  if (!facts.raw ())
    return {};
  rawprepare_settings p;
  p.flat_field = bool (facts.pre_gain);
  if (facts.traits ().color == sensor_color::unknown)
    {
      auto &gains
          = p.reference_gains.emplace (std::array{ 1.f, 1.f, 1.f, 1.f });
      if (const auto &neutral = facts.as_shot_neutral)
        for (int i = 0; i < 3; ++i)
          gains[i] = (*neutral)[1] / (*neutral)[i];
    }
  return initial_settings{ p };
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
  if (p.reference_gains
      && !std::ranges::all_of (*p.reference_gains, [] (float gain)
                                 { return gain >= 1e-6f && gain <= 1e6f; }))
    return false;
  if (const auto &levels = p.levels)
    {
      const auto [lowest, highest] = std::ranges::minmax (levels->black);
      // leave headroom for both out-of-range samples and sensor gains
      return lowest >= 0 && highest < raw_levels::max_code
             && levels->white >= 0 && levels->white <= raw_levels::max_code
             && levels->effective_white () - highest >= 1e-20f;
    }
  return true;
}

static sensor_levels
_saturation (const rawprepare_settings &p, const operation_frame &frame,
             const sensor_levels &)
{
  return sensor_gains (p, *frame.facts);
}

using s = rawprepare_settings;
static void
_add_levels (operation_fields &fields)
{
  fields.emplace ("levels", std::vector<float>{});
}

static void
_add_borders (operation_fields &fields)
{
  fields.emplace ("borders", std::vector<float>{});
}

static void
_add_flat_field (operation_fields &fields)
{
  fields.emplace ("flat_field", false);
}

static const field<s> _borders{
  .key = "borders",
  .value = { &s::borders,
             [] (const auto &v)
               {
                 return v ? std::vector<float> (v->begin (), v->end ())
                          : std::vector<float>{};
               },
             [] (const std::vector<float> &saved, auto &v)
               {
                 if (saved.empty ())
                   return true;
                 if (saved.size () != 4
                     || !std::ranges::all_of (saved,
                                              [] (float value)
                                                {
                                                  return value >= 0
                                                         && value <= 65535
                                                         && std::floor (value)
                                                                == value;
                                                }))
                   return false;
                 std::ranges::copy (saved, v.emplace ().begin ());
                 return true;
               } },
  .label = N_ ("crop"),
  .hidden = true
};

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
  .label = N_ ("sensor gains"),
  .hidden = true
};

static const field<s> _levels{
  .key = "levels",
  .value
  = { &s::levels,
      [] (const std::optional<raw_levels> &levels)
        {
          if (!levels)
            return std::vector<float>{};
          const auto &b = levels->black;
          return std::vector{ b[0], b[1], b[2], b[3], levels->white };
        },
      [] (const std::vector<float> &saved, std::optional<raw_levels> &levels)
        {
          if (saved.empty ())
            return true;
          if (saved.size () != 5)
            return false;
          levels.emplace (std::array{ saved[0], saved[1], saved[2], saved[3] },
                          saved[4]);
          return true;
        } },
  .label = N_ ("sensor levels"),
  .hidden = true
};

extern const operation_spec rawprepare_spec = operation_definition<s>{
  .label = N_ ("raw black/white point"),
  .model = color_model::none,
  .fields = { _gains,
              _levels,
              _borders,
              { .key = "flat_field",
                .value = &s::flat_field,
                .label = N_ ("flat field correction"),
                .hidden = true } },
  .needs = _needs,
  .memory = [] (const s &p, const operation_frame &frame) -> operation_memory
    {
      const bool gained
          = sensor_gains (p, *frame.facts) != std::array{ 1.f, 1.f, 1.f, 1.f };
      const bool linear = frame.facts->kind () == input_kind::linear_raw;
      const auto &map
          = linear ? frame.facts->post_gain : frame.facts->pre_gain;
      const bool flat = p.flat_field && map;
      return { .fixed_bytes = flat ? map->values.size () * sizeof (float) : 0,
               .managed_bytes_per_pixel
               = linear ? (1 + int (flat)) * 4 * sizeof (float)
                        : (int (gained) + int (flat)) * sizeof (float) };
    },
  .geometry = _geometry,
  .valid = _valid,
  .reads = picture::codes,
  .gives = picture::mosaic,
  .order = 1,
  .initial = _initial,
  .lacks = _lacks,
  .readout =
      [] (const s &p, const input_facts &facts)
    {
      const auto levels = p.sensor_levels (facts);
      return sensor_readout{ p.active (facts), levels.black,
                             levels.effective_white () };
    },
  .saturation = _saturation,
  .presets
  = { { N_ ("passthrough"),
        { .levels = raw_levels{}, .borders = std::array{ 0, 0, 0, 0 } },
        { "levels", "borders", "flat_field" } } },
  .upgrades = { _add_levels, _add_borders, _add_flat_field },
  .instances = instance_policy::single,
  .unsafe_copy = true,
  .preserve_on_overwrite = true
};
}
