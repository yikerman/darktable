/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <array>
#include <cmath>
#include <stdexcept>

namespace dt
{
// opposing Deriche recurrences, with constant continuation
inline std::array<float, 8>
gaussian_coefficients (double sigma, int order = 0)
{
  if (!(sigma > 0 && std::isfinite (sigma)))
    throw std::invalid_argument ("invalid gaussian radius");
  const double alpha = 1.695 / sigma;
  const double e = std::exp (-alpha), ee = e * e;
  if (float (e) == 1.f)
    throw std::invalid_argument (
        "gaussian radius exceeds recurrence precision");
  const double norm = (1 - e) * (1 - e);
  const double ae = e == 0 ? 0 : alpha * e;
  double a0, a1, a2, a3;
  switch (order)
    {
    case 0:
      a0 = norm / (1 + 2 * ae - ee);
      a1 = a0 * (ae - e);
      a2 = a0 * (ae + e);
      a3 = -a0 * ee;
      break;
    case 1:
      a0 = norm;
      a1 = a3 = 0;
      a2 = -a0;
      break;
    case 2:
      {
        // cancel the division by exp(-alpha) before it underflows at small
        // radii
        const double v = (1 - e) / (1 + e);
        a0 = 2 * v * v * v;
        a1 = -a0 * (e + .5 * (1 - ee));
        a2 = a0 * (e - .5 * (1 - ee));
        a3 = -a0 * ee;
        break;
      }
    default:
      throw std::invalid_argument ("invalid gaussian order");
    }
  return { float (a0),
           float (a1),
           float (a2),
           float (a3),
           float (-2 * e),
           float (ee),
           float ((a0 + a1) / norm),
           float ((a2 + a3) / norm) };
}
}
