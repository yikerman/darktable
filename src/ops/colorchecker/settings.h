/*
    This file is part of darktable,
    Copyright (C) 2016-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ir/edit_binding.h"
#include "ops/colorchecker/patches.h"

namespace dt::ops
{
constexpr std::size_t checker_limit = 49;

// each pair holds source and target D50 Lab. selected swatches and display
// units are properties of an editor, never of the saved photograph
std::vector<chart::patch> checker_patches (const std::vector<float> &values);
std::vector<float> checker_values (std::span<const chart::patch> patches);

struct colorchecker_settings
{
  static constexpr auto name = "colorchecker";
  static constexpr auto aliases = "profile|lut|color grading";
  std::vector<chart::patch> patches;

  colorchecker_settings (); // the unchanged colors of a common chart
  explicit colorchecker_settings (std::vector<chart::patch> patches)
      : patches (std::move (patches))
  {
  }
};
}
