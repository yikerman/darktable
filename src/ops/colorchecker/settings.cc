/*
    This file is part of darktable,
    Copyright (C) 2016-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "settings.h"
#include "ir/operation_definition.hpp"
#include "presets.h"
#include <algorithm>

namespace dt::ops
{
std::vector<chart::patch>
checker_patches (const std::vector<float> &data)
{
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

colorchecker_settings::colorchecker_settings ()
    : patches (checker_patches (checker_defaults ()))
{
}

static bool
_valid (const colorchecker_settings &s)
{
  const auto &p = s.patches;
  if (p.size () > checker_limit)
    return false;
  for (std::size_t i = 0; i < p.size (); ++i)
    for (std::size_t j = 0; j < i; ++j)
      if (p[i].source == p[j].source)
        return false;
  return true;
}

static operation_memory
_memory (const colorchecker_settings &s, const operation_frame &)
{
  const auto n = s.patches.size ();
  // augmented spline system, four orthogonal columns and the two table copies
  const auto rows
      = (n + 4) * ((n + 7) * sizeof (double) + sizeof (std::vector<double>));
  return { 0, rows + n * (4 * sizeof (double) + sizeof (chart::patch))
                  + 2 * (6 * n + 12) * sizeof (float) };
}

using definition = operation_definition<colorchecker_settings>;

static std::vector<definition::preset>
_presets ()
{
  std::vector<definition::preset> result;
  for (const auto &choice : checker_presets ())
    result.push_back (
        { choice.label,
          colorchecker_settings (checker_patches (
              field_of<std::vector<float>> (choice.fields, "patches"))) });
  return result;
}

static bool
_load (const std::vector<float> &saved, std::vector<chart::patch> &patches)
{
  if (saved.size () % 6)
    return false;
  patches = checker_patches (saved);
  return true;
}

extern const operation_spec colorchecker_spec = definition{
  .label = "color look up table",
  .model = color_model::lab,
  .fields = { { .key = "patches",
                .value = { &colorchecker_settings::patches,
                           [] (const std::vector<chart::patch> &patches)
                             { return checker_values (patches); }, _load },
                .label = "Lab patches" } },
  .memory = _memory,
  .valid = _valid,
  .order = 30,
  .presets = _presets ()
};
}
