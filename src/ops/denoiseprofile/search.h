/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once
#include "ops/denoiseprofile/settings.h"
#include <cmath>

namespace dt::ops
{
struct denoise_search
{
  int radius, patch;
  float scale, scattering;

  denoise_search (const denoiseprofile_settings &p, double frame_scale,
                  bool preview)
      : radius (int (p.nbhood)), scale (float (std::min (frame_scale, 1.))),
        scattering (p.scattering)
  {
    patch = int (std::ceil (p.radius * scale));
    if (preview)
      {
        const int reach = int (_spread (radius, radius) * scattering + radius);
        radius = std::min (3, radius);
        scattering = float ((reach - radius) / _spread (radius, radius));
      }
  }

  int
  offset (int i, int j) const
  {
    return int (scale * (_spread (i, j) * scattering + i));
  }
  static double
  _spread (int i, int j)
  {
    return (i * i * i + 7. * i * std::sqrt (std::abs (j))) / 6.;
  }
};
}
