/*
    This file is part of darktable,
    Copyright (C) 2016-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/colorchecker/patches.h"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <stdexcept>

namespace dt::chart
{
static void
_require (bool condition)
{
  if (!condition)
    throw std::invalid_argument ("invalid chart measurements");
}

std::vector<float>
checker_table (std::span<const patch> patches)
{
  _require (patches.size () <= max_anchors);
  const int n = int (patches.size ()), width = n + 4;
  std::vector<float> table (3 * (n + width));
  for (int c = 0; c < 3; ++c)
    table[3 * n + c * width + n + 1 + c] = 1;
  if (!n)
    return table;
  for (int i = 0; i < n; ++i)
    {
      for (const auto &color : { patches[i].source, patches[i].reference })
        for (float v : color)
          _require (std::isfinite (v));
      std::ranges::copy (patches[i].source, table.begin () + 3 * i);
    }

  // independent columns of [1 L a b] keep the displacement defined for
  // collinear anchors and channels with no variation
  const auto feature = [&] (int i, int j)
    { return j == 0 ? 1. : double (patches[i].source[j - 1]); };
  std::vector<int> basis;
  std::vector<std::vector<double>> orthogonal;
  for (int j = 0; j < 4; ++j)
    {
      std::vector<double> v (n);
      for (int i = 0; i < n; ++i)
        v[i] = feature (i, j);
      for (const auto &u : orthogonal)
        {
          const double projection
              = std::inner_product (u.begin (), u.end (), v.begin (), 0.);
          for (int i = 0; i < n; ++i)
            v[i] -= projection * u[i];
        }
      const double norm = std::sqrt (
          std::inner_product (v.begin (), v.end (), v.begin (), 0.));
      if (norm <= 1e-7)
        continue;
      for (auto &x : v)
        x /= norm;
      orthogonal.push_back (std::move (v));
      basis.push_back (j);
    }

  // thin-plate interpolation system [K P; P^T 0] with three right-hand sides
  const int size = n + int (basis.size ());
  std::vector<std::vector<double>> rows (size, std::vector<double> (size + 3));
  for (int i = 0; i < n; ++i)
    {
      for (int j = 0; j < i; ++j)
        {
          double r2 = 0;
          for (int c = 0; c < 3; ++c)
            {
              const double d
                  = double (patches[i].source[c]) - patches[j].source[c];
              r2 += d * d;
            }
          if (!r2)
            throw std::invalid_argument ("duplicate chart input color");
          rows[i][j] = rows[j][i] = r2 * std::log (std::max (1e-8, r2));
        }
      for (int j = n; j < size; ++j)
        rows[j][i] = rows[i][j] = feature (i, basis[j - n]);
      for (int c = 0; c < 3; ++c)
        rows[i][size + c]
            = double (patches[i].reference[c]) - patches[i].source[c];
    }
  for (int i = 0; i < size; ++i)
    {
      auto pivot = std::max_element (
          rows.begin () + i, rows.end (), [i] (const auto &a, const auto &b)
            { return std::abs (a[i]) < std::abs (b[i]); });
      if (std::abs ((*pivot)[i]) <= 1e-15)
        throw std::invalid_argument ("singular chart calibration");
      rows[i].swap (*pivot);
      const double diagonal = rows[i][i];
      for (int j = i; j < size + 3; ++j)
        rows[i][j] /= diagonal;
      for (int k = 0; k < size; ++k)
        if (k != i)
          {
            const double factor = rows[k][i];
            for (int j = i; j < size + 3; ++j)
              rows[k][j] -= factor * rows[i][j];
          }
    }
  for (int i = 0; i < size; ++i)
    for (int c = 0; c < 3; ++c)
      {
        const int column = i < n ? i : n + basis[i - n];
        const float coefficient = float (rows[i][size + c]);
        _require (std::isfinite (coefficient));
        table[3 * n + c * width + column] += coefficient;
      }
  // one patch scales each channel through zero. two add an intercept.
  // three also couple both other channels with the same coefficient.
  // keep the displacement fit for any axis that cannot span its targets
  if (n < 4)
    for (int c = 0; c < 3; ++c)
      {
        const auto x = [&] (int i) { return double (patches[i].source[c]); };
        const auto y
            = [&] (int i) { return double (patches[i].reference[c]); };
        const auto z = [&] (int i)
          {
            return double (patches[i].source[(c + 1) % 3])
                   + patches[i].source[(c + 2) % 3];
          };
        const double dx = n == 1 ? x (0) : x (1) - x (0);
        const double dy = n == 1 ? y (0) : y (1) - y (0);
        const double dz = n < 3 ? 0 : z (1) - z (0);
        const double u = n < 3 ? 0 : x (2) - x (0);
        const double v = n < 3 ? 0 : y (2) - y (0);
        const double w = n < 3 ? 1 : z (2) - z (0);
        const double determinant = dx * w - dz * u;
        if (!determinant)
          continue;
        const double slope = (dy * w - dz * v) / determinant;
        const double other = (dx * v - dy * u) / determinant;
        const double intercept
            = n == 1 ? 0 : y (0) - slope * x (0) - other * z (0);
        if (!std::isfinite (float (slope)) || !std::isfinite (float (other))
            || !std::isfinite (float (intercept)))
          continue;
        auto *row = table.data () + 3 * n + c * width;
        std::fill_n (row, n, 0.f);
        row[n] = intercept;
        for (int j = 0; j < 3; ++j)
          row[n + j + 1] = j == c ? slope : other;
      }
  return table;
}
}
