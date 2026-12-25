/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/bound_target.h"

namespace dt::ops
{
struct sigmoid_settings
{
  static constexpr auto name = "sigmoid";
  float contrast = 1.5f, skew = 0, white = 1, black = .000152f;
  bool operator== (const sigmoid_settings &) const = default;
};
}

namespace dt
{
using ops::sigmoid_settings;

struct sigmoid_curve
{
  float white, relation, fog, film_power, paper_power, black;
};
sigmoid_curve prepare_sigmoid (const bound_target &target,
                               const sigmoid_settings &settings = {});
}
