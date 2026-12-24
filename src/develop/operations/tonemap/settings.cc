/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "settings.h"
#include "develop/render/lattice.h"

namespace dt::ops
{
static operation_support _support(const operation_values &params, operation_grid grid)
{
  const float sigma = tone_sigma(params.get("extent"), grid.width, grid.height);
  return lattice<3>::support(grid, sigma, tone_vertices(sigma, grid.width, grid.height));
}

extern const operation_spec tonemap_spec{
  "tonemap", "tone mapping", color_model::rgb,
  {{"contrast", "contrast compression", 2.5f, 1, 5, .01, 2},
   {"extent", "spatial extent (%)", 30.f, 0, 100, 1, 2}},
  _support
};
}
