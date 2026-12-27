/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <array>
#include <cmath>

namespace dt::ops
{
enum class film_stock
{
  monochrome,
  color
};

struct negadoctor_settings
{
  static constexpr auto name = "negadoctor";
  static constexpr auto aliases = "film|invert|negative|scan";
  film_stock stock = film_stock::color;
  using rgb = std::array<float, 3>;
  rgb base{ 1, .45f, .25f }, shadows{ 1, 1, 1 }, illuminant{ 1, 1, 1 };
  float dmax = 2.046f, offset = -.05f, black = .0755f, gamma = 4,
        soft_clip = .75f, ev = std::log2 (.9245f);

  rgb
  substrate () const
  {
    return stock == film_stock::color ? base
                                      : rgb{ base[0], base[0], base[0] };
  }
  bool operator== (const negadoctor_settings &) const = default;
};
}
