/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "session/chart/layout.h"

namespace dt::chart
{
struct sheet
{
  image_buffer rgb;
  quad corners = unit;
  double shrink = 1;
  std::optional<image_buffer> pfm{};
};

struct document
{
  std::string name, description;
  std::optional<sheet> source{}, reference{};
  layout pattern;
  std::vector<lab> it8;
  bool lab_pfm = false;

  bool has_pfm () const;
  void set_lab_pfm (bool lab);
};

enum class file
{
  image,
  pattern,
  colors,
  reference
};
void load (document &doc, file slot, const std::filesystem::path &path,
           bool lab_pfm);
document open (std::span<const std::filesystem::path> paths, bool lab_pfm);
calibration measure (const document &doc);
void save (const calibration &data, const std::filesystem::path &path);
}
