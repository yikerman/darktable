/*
    This file is part of darktable,
    Copyright (C) 2010-2026 darktable developers.

    Based on RawTherapee's CA_correct_RT.cc
    Copyright (C) 2008-2010 Emil Martinec <ejmartin@uchicago.edu>
    Copyright (C) 2018 Ingo Weyrich <heckflosse67@gmx.de>

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/cacorrect/fit.h"

#include <algorithm>
#include <cmath>

namespace dt::ops
{
using matrix = std::array<double, 256>;
using coefficients = std::array<double, 16>;

static bool
_solve (matrix m, coefficients &b, int n)
{
  for (int k = 0; k < n; ++k)
    {
      int pivot = k;
      for (int i = k + 1; i < n; ++i)
        if (std::abs (m[i * n + k]) > std::abs (m[pivot * n + k]))
          pivot = i;
      if (m[pivot * n + k] == 0)
        return false;
      for (int j = k; j < n; ++j)
        std::swap (m[k * n + j], m[pivot * n + j]);
      std::swap (b[k], b[pivot]);
      for (int i = k + 1; i < n; ++i)
        {
          const double factor = m[i * n + k] / m[k * n + k];
          for (int j = k + 1; j < n; ++j)
            m[i * n + j] -= factor * m[k * n + j];
          b[i] -= factor * b[k];
        }
    }
  for (int i = n - 1; i >= 0; --i)
    {
      for (int j = i + 1; j < n; ++j)
        b[i] -= m[i * n + j] * b[j];
      b[i] /= m[i * n + i];
      if (!std::isfinite (b[i]))
        return false;
    }
  return true;
}

static coefficients
_basis (int x, int y, int order)
{
  coefficients basis{};
  double v = 1;
  for (int i = 0; i < order; ++i, v *= y + 1)
    {
      double h = v;
      for (int j = 0; j < order; ++j, h *= x + 1)
        basis[i * order + j] = h;
    }
  return basis;
}

static float
_median (ca_fit::field shifts, int x, int y, int k)
{
  std::array<float, 9> samples;
  int i = 0;
  for (int dy = -1; dy <= 1; ++dy)
    for (int dx = -1; dx <= 1; ++dx)
      {
        const int u
            = x + dx < 0 || x + dx >= shifts.extent (1) ? x - dx : x + dx;
        const int v
            = y + dy < 0 || y + dy >= shifts.extent (0) ? y - dy : y + dy;
        samples[i++] = shifts[v, u, k];
      }
  std::ranges::nth_element (samples, samples.begin () + 4);
  return samples[4];
}

bool
ca_fit::fit (const ca_grid &grid, statistics stats, field shifts)
{
  for (int y = 0; y < grid.height; ++y)
    for (int x = 0; x < grid.width; ++x)
      {
        const bool measured = y * grid.block < grid.sensor.height + 8
                              && x * grid.block < grid.sensor.width + 8;
        for (int k = 0; k < 4; ++k)
          {
            const float d = stats[y, x, k, 2];
            const float s = d > 1e-10f ? stats[y, x, k, 1] / d : 17.f;
            if (std::abs (s) < 2.f)
              {
                sum[k] += s;
                squares[k] += s * s;
                ++count[k];
              }
            shifts[y, x, k] = measured ? s : 0.f;
          }
      }
  std::array<float, 4> variance;
  for (int k = 0; k < 4; ++k)
    {
      if (!count[k])
        return false;
      const float mean = sum[k] / count[k];
      variance[k] = squares[k] / count[k] - mean * mean;
    }

  std::array<matrix, 2> normal{};
  std::array<coefficients, 4> rhs{};
  std::array<int, 2> accepted{};
  const int n = order * order;
  for (int y = 0; y < grid.height; ++y)
    for (int x = 0; x < grid.width; ++x)
      {
        // the reference keeps the last quadratic's weight for both colors
        const float d = stats[y, x, 3, 2];
        const float weight
            = d > 1e-10f ? d / (1e-5f + stats[y, x, 3, 0]) : 0.f;
        const auto basis = _basis (x, y, order);
        for (int color = 0; color < 2; ++color)
          {
            const int k = 2 * color;
            const float a = _median (shifts, x, y, k),
                        b = _median (shifts, x, y, k + 1);
            if (a * a > 4 * variance[k] || b * b > 4 * variance[k + 1])
              continue;
            ++accepted[color];
            for (int i = 0; i < n; ++i)
              {
                for (int j = 0; j < n; ++j)
                  normal[color][i * n + j] += basis[i] * basis[j] * weight;
                rhs[k][i] += basis[i] * weight * a;
                rhs[k + 1][i] += basis[i] * weight * b;
              }
          }
      }

  const int blocks = std::ranges::min (accepted);
  if (blocks < 10)
    return false;
  if (blocks < 32 && order == 4)
    {
      // v1 read the flat prefix as a 4x4 system (cacorrect.c:812-838).
      // the bilinear terms 1, x, y, xy occupy these rows and columns
      if (!legacy_fit)
        {
          constexpr std::array terms{ 0, 1, 4, 5 };
          for (auto &m : normal)
            for (int i = 0; i < 4; ++i)
              for (int j = 0; j < 4; ++j)
                m[i * 4 + j] = m[terms[i] * n + terms[j]];
          for (auto &b : rhs)
            for (int i = 0; i < 4; ++i)
              b[i] = b[terms[i]];
        }
      order = 2;
    }
  const int size = order * order;
  for (int k = 0; k < 4; ++k)
    if (!_solve (normal[k / 2], rhs[k], size))
      return false;
  for (int y = 0; y < grid.height; ++y)
    for (int x = 0; x < grid.width; ++x)
      {
        const auto basis = _basis (x, y, order);
        for (int k = 0; k < 4; ++k)
          {
            double shift = 0;
            for (int i = 0; i < size; ++i)
              shift += basis[i] * rhs[k][i];
            shifts[y, x, k] = float (std::clamp (shift, -3.99, 3.99));
          }
      }
  return true;
}
}
