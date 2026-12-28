/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/coords.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <optional>

namespace dt::ops
{
enum class toneequal_filter
{
  none,
  averaged_guided,
  guided,
  averaged_eigf,
  eigf
};

enum class toneequal_method
{
  mean,
  lightness,
  value,
  sum,
  euclidean,
  power,
  geometric
};

struct toneequal_settings
{
  static constexpr auto name = "toneequal";
  static constexpr auto aliases
      = "tone curve|tone mapping|relight|background light|shadows highlights";
  std::array<float, 9> bands{};
  float smoothing = 0;
  toneequal_method method = toneequal_method::euclidean;
  toneequal_filter details = toneequal_filter::eigf;
  std::int32_t iterations = 1;
  float blending = 5, feathering = 1, quantization = 0, exposure_boost = 0,
        contrast_boost = 0;
  bool operator== (const toneequal_settings &) const = default;
  bool guided () const;
  bool averaged () const;
};

struct toneequal_grid
{
  int width, height;
  float radius;
  toneequal_grid (const toneequal_settings &, int width, int height);
};

struct toneequal_view
{
  bool
  monitor_codes () const
  {
    return mask;
  }
  bool mask = false;
};

struct toneequal_curve
{
  explicit toneequal_curve (const toneequal_settings &);
  double operator() (double ev) const;

private:
  double denominator;
  std::array<double, 8> factors{};
};

constexpr int toneequal_samples = 8193;
toneequal_settings toneequal_adjust (toneequal_settings p, float ev,
                                     float offset);

struct toneequal_reading
{
  std::array<int, 256> histogram{};
  float low, high;
  std::function<std::optional<float> (point_in<space::input>)> spot{};
};
toneequal_settings toneequal_auto (toneequal_settings p,
                                   const toneequal_reading &, bool contrast);
}
