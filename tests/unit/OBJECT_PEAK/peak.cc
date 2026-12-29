/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "dt_hl_ai_peak_cpu.h"
#include "dt_hl_ai_vertical_cpu.h"

#include <HalideBuffer.h>
#include <algorithm>
#include <cstdint>
#include <random>
#include <source_location>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace
{
using Halide::Runtime::Buffer;
using field = Buffer<std::int16_t, 2>;

void
check (bool ok, std::source_location where = std::source_location::current ())
{
  if (!ok)
    throw std::runtime_error ("object prompt check failed at "
                              + std::to_string (where.line ()));
}

auto
square (auto value)
{
  return value * value;
}

void
verify (field rows, int band)
{
  const int w = rows.width (), h = rows.height ();
  Buffer<int, 1> best (2);
  best (0) = 16;
  best (1) = -1;
  int depth = 16, position = -1;
  for (int start = 0; start < h; start += band)
    {
      auto part = rows.cropped (1, start, std::min (h - start, band));
      check (!dt_hl_ai_peak_cpu (part, best (0), best (1), best));
      // exhaustive search over every possible nearest column, including
      // columns where the prompt itself would be forbidden
      for (int y = start; y <= part.dim (1).max (); ++y)
        for (int x = 0; x < w; ++x)
          if (rows (x, y) > 0)
            {
              int distance = square (int (rows (x, y)));
              for (int i = 0; i < w; ++i)
                distance = std::min (
                    distance, square (x - i) + square (int (rows (i, y))));
              if (distance > depth)
                {
                  depth = distance;
                  position = y * w + x;
                }
            }
      check (best (0) == depth && best (1) == position);
    }
}

void
mask (Buffer<std::int32_t, 2> labels,
      const std::vector<std::pair<double, double>> &points)
{
  const int w = labels.width (), h = labels.height ();
  Buffer<double, 2> positive (2, std::max (1, int (points.size ())));
  for (int i = 0; i < std::ssize (points); ++i)
    {
      positive (0, i) = points[i].first;
      positive (1, i) = points[i].second;
    }
  positive.crop (1, 0, int (points.size ()));
  field distances (w, h);
  check (!dt_hl_ai_vertical_cpu (labels, positive, distances));
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x)
      {
        int d = w + h;
        for (int j = 0; j < h; ++j)
          if (labels (x, j) < 2)
            d = std::min (d, std::abs (j - y));
        const bool close = std::ranges::any_of (
            points, [=] (const auto &p)
              { return square (x - p.first) + square (y - p.second) < 64; });
        check (distances (x, y) == (close ? -d : d));
      }
  verify (distances, 7);
}
}

int
main ()
{
  for (auto [w, h] : std::vector<std::pair<int, int>>{
           { 1, 1 }, { 1, 18 }, { 19, 1 }, { 3, 38 }, { 49, 31 } })
    {
      Buffer<std::int32_t, 2> labels (w, h);
      mask (labels.fill (0), {});
      mask (labels.fill (2), { { 0., 0. }, { 0., 0. } });
      labels (w / 2, h / 2) = 1;
      mask (labels, { { -.5, -.5 } });
      labels (0, 0) = 0;
      mask (labels, {});
    }

  field rows (1025, 4);
  for (int i = 0; i < rows.width (); ++i)
    {
      rows (i, 0) = 4;
      rows (i, 1) = i > 128 && i < 896 ? 80 : 0;
      rows (i, 2) = 1024 - i;
      rows (i, 3) = i;
    }
  verify (rows, 1);
  verify (rows, 4);

  std::mt19937 random (17);
  for (int i = 0; i < 100; ++i)
    {
      Buffer<std::int32_t, 2> grid (1 + int (random () % 35),
                                    1 + int (random () % 36));
      for (auto &label : grid)
        label = random () % 53 ? 3 : 0;
      mask (grid,
            { { 0., 0. }, { grid.width () * .25, grid.height () * .25 } });
    }
}
