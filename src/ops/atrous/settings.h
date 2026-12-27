/*
    This file is part of darktable,
    Copyright (C) 2010-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ir/edit_binding.h"

namespace dt::ops
{
struct atrous_curve
{
  using knots = std::array<float, 6>;
  knots x{ 0, .2f, .4f, .6f, .8f, 1 };
  knots y{ .5f, .5f, .5f, .5f, .5f, .5f };

  float operator() (float position) const;
  atrous_curve brushed (float position, float level, float radius) const;
  bool operator== (const atrous_curve &) const = default;
};

struct atrous_settings
{
  static constexpr auto name = "atrous";
  static constexpr auto aliases = "sharpness|acutance|local contrast|clarity";
  atrous_curve luma{}, chroma{}, edges{};
  atrous_curve luma_noise{ .y = {} }, chroma_noise{ .y = {} };
  float mix = 1;

  atrous_settings mixed () const;
  bool operator== (const atrous_settings &) const = default;
};

std::vector<float> atrous_scales (const operation_frame &frame);
}
