/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/denoiseprofile/settings.h"
#include <algorithm>
#include <cmath>
#include <limits>

namespace dt::ops
{
std::span<const noise_measurement>
noise_profiles (const input_facts &facts)
{
  struct camera
  {
    const char *make, *model;
    std::span<const noise_measurement> profiles;
  };
#include "noiseprofiles.inc"
  for (const auto &entry : cameras)
    if (facts.model == entry.model && facts.make.contains (entry.make))
      return entry.profiles;
  return {};
}

noise_selection
select_noise (const input_facts &facts, bool compensate)
{
  const int shift
      = compensate ? int (std::clamp (facts.highlight_bias, 0.f, 30.f)) : 0;
  const int iso
      = int (std::min<double> (facts.iso, std::numeric_limits<int>::max ()))
        >> shift;
  const auto profiles = noise_profiles (facts);
  const auto hi
      = std::ranges::lower_bound (profiles, iso, {}, &noise_measurement::iso);
  if (hi != profiles.end ())
    {
      if (hi->iso == iso)
        return { noise_source::measured, hi->noise, iso, shift };
      if (hi != profiles.begin ())
        {
          const auto &lo = *std::prev (hi);
          const float t = float (iso - lo.iso) / (hi->iso - lo.iso);
          noise_profile noise;
          for (int c = 0; c < 3; ++c)
            {
              noise.a[c] = std::lerp (lo.noise.a[c], hi->noise.a[c], t);
              noise.b[c] = std::lerp (lo.noise.b[c], hi->noise.b[c], t);
            }
          return { noise_source::interpolated, noise, iso, shift };
        }
    }
  if (facts.dng_noise)
    return { noise_source::embedded, *facts.dng_noise, iso, shift };
  return { noise_source::generic, {}, iso, shift };
}

static void
_infer (denoiseprofile_settings &p, float a)
{
  p.radius = std::floor (std::min (8.f, 1.f + a * 15000.f + a * a * 300000.f));
  p.scattering = std::min (3000.f * a, 1.f);
  p.shadows = std::clamp (.1f - .1f * std::log (a), .7f, 1.8f);
  p.bias = -std::max (5.f + .5f * std::log (a), 0.f);
}

denoiseprofile_settings
denoiseprofile_defaults (const input_facts &facts)
{
  denoiseprofile_settings p;
  p.compensate_hilite_pres = facts.highlight_bias >= 1;
  _infer (p, select_noise (facts, p.compensate_hilite_pres).noise.a[1]);
  return p;
}

denoiseprofile_settings
resolve_denoise (denoiseprofile_settings p, const input_facts &facts)
{
  if (!p.profile)
    p.profile = select_noise (facts, p.compensate_hilite_pres).noise;
  if (p.automatic ())
    _infer (p, p.profile->a[1] * p.overshooting);
  return p;
}
}
