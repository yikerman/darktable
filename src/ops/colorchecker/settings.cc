/*
    This file is part of darktable,
    Copyright (C) 2016-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "settings.h"
#include "presets.h"
#include <algorithm>

namespace dt::ops
{
std::vector<chart::patch>
checker_patches (const operation_values &values)
{
  const auto &data = values.get<std::vector<float>> ("patches");
  std::vector<chart::patch> patches;
  patches.reserve (data.size () / 6);
  for (std::size_t i = 0; i < data.size (); i += 6)
    patches.push_back ({ std::to_string (i / 6),
                         { data[i], data[i + 1], data[i + 2] },
                         { data[i + 3], data[i + 4], data[i + 5] } });
  return patches;
}

std::vector<float>
checker_values (std::span<const chart::patch> patches)
{
  std::vector<float> data;
  data.reserve (6 * patches.size ());
  for (const auto &p : patches)
    {
      data.insert (data.end (), p.source.begin (), p.source.end ());
      data.insert (data.end (), p.reference.begin (), p.reference.end ());
    }
  return data;
}

static bool
_valid (const operation_values &values)
{
  const auto &p = values.get<std::vector<float>> ("patches");
  if (p.size () % 6 || p.size () > 6 * checker_limit)
    return false;
  for (std::size_t i = 0; i < p.size (); i += 6)
    for (std::size_t j = 0; j < i; j += 6)
      if (std::equal (p.data () + i, p.data () + i + 3, p.data () + j))
        return false;
  return true;
}

static operation_support
_support (const operation_values &values, operation_grid)
{
  const auto n = values.get<std::vector<float>> ("patches").size () / 6;
  // augmented spline system, four orthogonal columns and the two table copies
  const auto rows
      = (n + 4) * ((n + 7) * sizeof (double) + sizeof (std::vector<double>));
  return { 0, 0,
           rows + n * (4 * sizeof (double) + sizeof (chart::patch))
               + 2 * (6 * n + 12) * sizeof (float) };
}

extern const operation_spec colorchecker_spec{
  .name = "colorchecker",
  .label = "color look up table",
  .model = color_model::lab,
  .fields = { { "patches", "Lab patches", checker_defaults () } },
  .support = _support,
  .valid = _valid,
  .presets = checker_presets ()
};
}
