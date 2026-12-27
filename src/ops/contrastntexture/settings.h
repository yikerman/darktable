/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <algorithm>
#include <cmath>
#include <numbers>

namespace dt::ops
{
enum class texture_band
{
  coarse,
  medium,
  fine,
  lowpass
};

struct contrastntexture_view
{
  bool
  monitor_codes () const
  {
    return true;
  }
  texture_band band{};
};

struct contrastntexture_settings
{
  static constexpr auto name = "contrastntexture";
  static constexpr auto aliases = "local contrast|texture|clarity|detail "
                                  "enhancement|highlights and shadows";
  float base_detail_level = 5;
  float gain_coarse = 0, gain_medium = 0, gain_fine = 0;
  float gain_highlights = 0, gain_shadows = 0;
  float halo_control = 0, noise_bias = .001f;

  bool operator== (const contrastntexture_settings &) const = default;
};

// each octave halves the detail size. gains are anchored to two pixels at
// full resolution, even when a preview cannot resolve the finest levels
struct texture_pyramid
{
  float diameter, fine;
  int last;

  texture_pyramid (float side, float base, double scale = 1)
      : diameter (side * std::exp2 (-base)),
        fine (float (std::log2 (side / scale)) - base - 1),
        last (std::clamp (int (std::floor (std::log2 (diameter))), 0, 19))
  {
  }

  float
  noise (int level, float bias) const
  {
    return bias * std::exp2 (std::min (0.f, level - fine));
  }

  float
  gain (int level, const contrastntexture_settings &p,
        const contrastntexture_view *view) const
  {
    const float t = fine > 0 ? std::min (level / fine, 1.f) : 1.f;
    const float s = std::sin (std::numbers::pi_v<float> * (t - .5f));
    const float outer = s * s;
    if (view && view->band != texture_band::lowpass)
      {
        if (view->band == texture_band::medium)
          return 1 - outer;
        return (view->band == texture_band::coarse) == (t < .5f) ? outer : 0;
      }
    return (1 - outer) * p.gain_medium
           + outer * (t < .5f ? p.gain_coarse : p.gain_fine);
  }
};
}
