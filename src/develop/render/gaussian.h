/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <array>
#include <cmath>

namespace dt
{
// opposing zero-order Deriche recurrences, with constant continuation
inline std::array<float, 8> gaussian_coefficients(double sigma)
{
  const double alpha = 1.695 / sigma;
  const double e = std::exp(-alpha), ee = e * e;
  const double norm = (1 - e) * (1 - e);
  const double k = norm / (1 + 2 * alpha * e - ee);
  const double a1 = k * (alpha - 1) * e, a2 = k * (alpha + 1) * e, a3 = -k * ee;
  return {float(k), float(a1), float(a2), float(a3), float(-2 * e), float(ee),
          float((k + a1) / norm), float((a2 + a3) / norm)};
}
}
