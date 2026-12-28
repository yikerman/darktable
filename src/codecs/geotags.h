/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "codecs/camera_facts.h"

#include <set>

namespace dt::geo
{
struct embedded_fields
{
  metadata_fields metadata;
  std::optional<int> rating;
  std::set<std::string> tags;
  std::set<int> labels;
};

embedded_fields read_fields (std::span<const std::uint8_t> bytes);
}
