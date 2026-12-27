/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/blurs/settings.h"

#include <array>
#include <numbers>

namespace dt::ops
{
namespace
{
constexpr float pi = std::numbers::pi_v<float>;

void
_motion (std::vector<float> &shape, int width, float radius,
         const blurs_settings &p, float turn)
{
  const float a = p.curvature / 2;
  const float c = -a * p.offset * p.offset + p.offset;
  const float angle = -pi / 4 - (p.angle + turn);
  const float co = std::cos (angle), si = std::sin (angle);
  const float eps = 1.f / width;
  // eight samples per pixel, including both sides of a rounding boundary
  for (int i = 0; i < 8 * width; ++i)
    {
      const float x = (i / 8.f - 1) / radius - 1;
      const float u = x - p.offset;
      const float y = u * u * a + u + c;
      const float col = (x * co - y * si + 1) * radius;
      const float row = (x * si + y * co + 1) * radius;
      for (float dx : { -eps, eps })
        for (float dy : { -eps, eps })
          {
            const int j = int (std::lround (col + dx));
            const int k = int (std::lround (row + dy));
            if (j > 0 && j < width - 1 && k > 0 && k < width - 1)
              shape[k * width + j] = 1;
          }
    }
}

void
_smooth (std::vector<float> &shape, int width)
{
  // the separable cubic B-spline softens the edges of the aperture
  constexpr std::array weights{ 1, 4, 6, 4, 1 };
  std::vector<float> other (shape.size ());
  for (int pass = 0; pass < 2; ++pass)
    {
      for (int i = 0; i < width; ++i)
        for (int j = 0; j < width; ++j)
          {
            float sum = 0;
            for (int d = -2; d <= 2; ++d)
              sum += weights[d + 2]
                     * shape[i * width + std::clamp (j + d, 0, width - 1)];
            other[j * width + i] = sum / 16;
          }
      shape.swap (other);
    }
}
}

std::vector<float>
blur_shape (const blurs_settings &p, int width, bool preview)
{
  std::vector<float> shape (width * width);
  const float radius = (width - 1) / 2.f - 1;
  // the kernel samples the source, so an impulse shows the opposite offsets
  const float turn = preview ? 0.f : pi;
  if (p.type == blur_type::motion)
    _motion (shape, width, radius, p, turn);
  else
    {
      const float n = p.blades, k = p.linearity, m = pi * p.concavity;
      const float top = std::cos ((2 * std::asin (k) + m) / (2 * n));
      const float rotation = p.rotation + turn;
      for (int i = 1; i < width; ++i)
        for (int j = 1; j < width; ++j)
          {
            // the reference measures angles from the vertical
            const float x = (i - 1) / radius - 1, y = (j - 1) / radius - 1;
            const float r2 = x * x + y * y;
            if (p.type == blur_type::gaussian)
              shape[i * width + j] = std::exp (-4 * r2);
            else
              {
                const float v = std::cos (n * (std::atan2 (y, x) + rotation));
                const float edge
                    = top / std::cos ((2 * std::asin (k * v) + m) / (2 * n));
                shape[i * width + j] = edge >= std::sqrt (r2) + 1.f / width;
              }
          }
    }
  if (p.type != blur_type::gaussian)
    _smooth (shape, width);
  return shape;
}
}
