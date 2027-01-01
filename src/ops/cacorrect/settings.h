/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

namespace dt::ops
{
struct cacorrect_settings
{
  static constexpr auto name = "cacorrect";
  enum class passes
  {
    once,
    twice,
    three,
    four,
    five
  };

  passes iterations = passes::twice;
  bool avoidshift = false;
  bool legacy_fit = false;

  bool operator== (const cacorrect_settings &) const = default;
};
}
