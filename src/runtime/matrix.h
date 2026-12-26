/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <array>
#include <lcms2_plugin.h>
#include <stdexcept>

// products of color matrices, in double precision
namespace dt
{
// from three contributions of each input, adjacent as in kernels/color.h
template <std::size_t N>
inline cmsMAT3
matrix_of (const std::array<float, N> &columns)
{
  cmsMAT3 out;
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j)
      out.v[i].n[j] = columns[3 * j + i];
  return out;
}

inline cmsMAT3
product (const cmsMAT3 &a, const cmsMAT3 &b)
{
  cmsMAT3 result;
  _cmsMAT3per (&result, &a, &b);
  return result;
}

inline cmsMAT3
inverse (const cmsMAT3 &m)
{
  cmsMAT3 result;
  if (!_cmsMAT3inverse (&m, &result))
    throw std::invalid_argument ("singular color matrix");
  return result;
}

inline cmsVEC3
applied (const cmsMAT3 &m, const cmsVEC3 &v)
{
  cmsVEC3 result;
  _cmsMAT3eval (&result, &m, &v);
  return result;
}

inline cmsMAT3
diagonal (const cmsVEC3 &v)
{
  return {
    { { { v.n[0], 0, 0 } }, { { 0, v.n[1], 0 } }, { { 0, 0, v.n[2] } } }
  };
}

// from one light to another, by gains on the responses of these cones
inline cmsMAT3
adaptation (const cmsMAT3 &cones, const cmsVEC3 &from, const cmsVEC3 &to)
{
  const auto a = applied (cones, from), b = applied (cones, to);
  return product (inverse (cones),
                  product (diagonal ({ { b.n[0] / a.n[0], b.n[1] / a.n[1],
                                         b.n[2] / a.n[2] } }),
                           cones));
}

// the change of white that ICC profiles use
inline cmsMAT3
adaptation (const cmsCIEXYZ &from, const cmsCIEXYZ &to)
{
  cmsMAT3 result;
  for (int j = 0; j < 3; ++j)
    {
      const cmsCIEXYZ unit{ double (j == 0), double (j == 1),
                            double (j == 2) };
      cmsCIEXYZ column;
      if (!cmsAdaptToIlluminant (&column, &from, &to, &unit))
        throw std::invalid_argument ("invalid white");
      result.v[0].n[j] = column.X;
      result.v[1].n[j] = column.Y;
      result.v[2].n[j] = column.Z;
    }
  return result;
}

inline std::array<float, 9>
columns (const cmsMAT3 &m)
{
  std::array<float, 9> out;
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j)
      out[3 * j + i] = m.v[i].n[j];
  return out;
}
}
