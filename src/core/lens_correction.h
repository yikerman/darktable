/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <array>
#include <optional>
#include <variant>
#include <vector>

namespace dt
{
struct lens_knot
{
  float radius, distortion, red, blue, vignetting;
  bool operator== (const lens_knot &) const = default;
};

struct sony_lens
{
  std::vector<lens_knot> knots;
  bool operator== (const sony_lens &) const = default;
};

struct fuji_lens
{
  std::vector<lens_knot> knots;
  bool operator== (const fuji_lens &) const = default;
};

struct dng_lens
{
  std::vector<std::array<float, 4>> warp{};
  std::optional<std::array<float, 5>> vignette{};
  bool operator== (const dng_lens &) const = default;
};

struct olympus_lens
{
  std::array<float, 4> distortion{ 0, 0, 0, 1 };
  std::array<float, 6> tca{};
  bool operator== (const olympus_lens &) const = default;
};

struct panasonic_lens
{
  float a, b, c, scale;
  bool operator== (const panasonic_lens &) const = default;
};

using lens_correction = std::variant<std::monostate, sony_lens, fuji_lens,
                                     dng_lens, olympus_lens, panasonic_lens>;
}
