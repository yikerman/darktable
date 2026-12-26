/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "tests/laws/generate.hpp"

// pictures for the laws, and what compares them
namespace dt::laws
{
enum class brightness
{
  common, // up to 16 times white
  sun,    // some samples are 1e4 to 1e5
  any     // up to the 1e9 that a decoder can give
};
// each sample on its own, some of them below black
image_buffer noise (dice &, pixel_rect, sample_format, sample_grid,
                    float white, brightness);
// the same light on every grid. a wave is 96 samples or more of the full grid
image_buffer smooth (dice, pixel_rect, sample_format, sample_grid);
image_buffer uniform (pixel_rect, sample_format, float level);
// a smooth picture on half the grid, whose samples lie between those of this
// one
image_buffer halved (const image_buffer &);
// 95% of the samples in the region differ by no more, relative to one or to a
// larger value
float most_differ_by (const image_buffer &expected, const image_buffer &actual,
                      pixel_rect region);

image_buffer replaced_outside (const image_buffer &, pixel_rect kept, dice &,
                               brightness);
// some or most samples become NaN, infinite or larger than any light
image_buffer spoiled (const image_buffer &, dice &);
// the size of the largest sample, infinite for NaN
float largest (const image_buffer &);
std::optional<std::string> first_not_finite (const image_buffer &);

struct sample_difference
{
  // to the value, or to one if that is more. to 100 for Lab
  float relative = 0;
  int x = 0, y = 0, c = 0;
  float expected = 0, actual = 0;
};
// the largest in the region. NaN equals only itself
sample_difference difference (const image_buffer &expected,
                              const image_buffer &actual, pixel_rect region);

std::string describe (const sample_difference &);
std::string describe (pixel_rect);
}
