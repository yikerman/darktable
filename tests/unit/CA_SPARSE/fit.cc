/*
    This file is part of darktable,
    Copyright (C) 2027 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/cacorrect/fit.h"

#include <cmath>
#include <stdexcept>
#include <vector>

using namespace dt::ops;

static void
_ramp (ca_fit &fit, int w, int h, int order, bool outlier = false)
{
  const ca_grid grid{ { 0, 0, w * ca_grid::block - 48,
                        h * ca_grid::block - 48 } };
  std::vector<float> samples (12 * grid.size ()), shifts (4 * grid.size ());
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x)
      {
        const float u = x - (w - 1) / 2.f, v = y - (h - 1) / 2.f;
        const std::array d{ v, u, -v, h == 5 ? u * v : -u };
        // two neighbors reflected at the top left reject just one red block
        const bool reject = outlier && y == 1 && x < 2;
        for (int k = 0; k < 4; ++k)
          {
            const int i = 12 * (y * w + x) + 3 * k;
            samples[i] = 4 - 1e-5f;
            samples[i + 1] = reject && k == 0 ? 1.7f : d[k] / 8;
            samples[i + 2] = 1;
          }
      }
  const ca_fit::field result (shifts.data (), h, w);
  const bool solved
      = fit.fit (grid, ca_fit::statistics (samples.data (), h, w), result);
  if (solved != (order != 0))
    throw std::runtime_error ("wrong CA fit availability");
  if (!solved)
    return;
  if (fit.order != order)
    throw std::runtime_error ("wrong CA fit order");

  const auto near = [] (float a, float b) { return std::abs (a - b) < 1e-6f; };
  // reflection moves each endpoint of a ramp one step inward. projecting
  // those medians onto centered coordinates gives this slope for n sites
  const auto slope = [] (int n) { return (1 - 12.f / (n * (n + 1))) / 8; };
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x)
      {
        const float u = x - (w - 1) / 2.f, v = y - (h - 1) / 2.f;
        // four rows determine a cubic exactly. for the 5x5 product the
        // median field has sum(uv * median) = 6 and sum((uv)^2) = 100
        const float vertical
            = order == 4 ? std::copysign (1 / 16.f, v) : slope (h) * v;
        if (!near (result[y, x, 2], -vertical)
            || (!outlier && !near (result[y, x, 0], vertical)))
          throw std::runtime_error ("wrong vertical CA displacement");
        if (order == 2)
          {
            const float horizontal = h == 5 ? .06f * u * v : -slope (w) * u;
            if (!near (result[y, x, 3], horizontal)
                || (!outlier && !near (result[y, x, 1], slope (w) * u)))
              throw std::runtime_error ("wrong horizontal CA displacement");
          }
      }
}

int
main ()
{
  ca_fit small, minimum, product, boundary;
  _ramp (small, 3, 3, 0);
  _ramp (minimum, 5, 2, 2);
  _ramp (product, 5, 5, 2);
  _ramp (boundary, 8, 4, 4);
  _ramp (boundary, 8, 4, 2, true);
  _ramp (boundary, 8, 4, 2);
}
