/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ir/edit_binding.h"

namespace dt::ops
{
enum class repair
{
  clone,
  heal,
  blur,
  fill
};

// layer 0 is the image itself, 1 to residual - 1 are wavelet details from fine
// to coarse. the residual keeps its number whatever the number of details
constexpr int residual = 16;

struct retouch_stroke
{
  drawn_shape shape = ellipse{ { .5f, .5f }, .02f, .02f };
  repair algorithm = repair::heal;
  std::int32_t layer = 0;
  float opacity = 1;
  // the source is offset by a fraction of the full image and turned around
  // the center of the shape
  mask_point source{ 0, 0 };
  float angle = 0;
  bool bilateral = false;
  float radius = 10;    // samples at full resolution
  bool colored = false; // or erased to the brightness alone
  std::array<float, 3> color{};
  float brightness = 0;
  bool operator== (const retouch_stroke &) const = default;

  std::array<float, 3> fill () const;
};

struct retouch_settings
{
  static constexpr auto name = "retouch";
  static constexpr auto aliases = "split-frequency|healing|cloning|stamp|blur|"
                                  "fill|wavelets|spot removal";
  std::vector<retouch_stroke> strokes{};
  std::int32_t scales = 0, merge = 0;
  bool operator== (const retouch_settings &) const = default;
};

struct retouch_view
{
  std::int32_t layer = 0;
  bool isolate = false, coverage = false, suppress = false;
  std::vector<float> levels{}; // black, gray and white, measured if empty
};

// everything about one stroke that follows from the full image alone, so
// that each tile sees the same repair
struct placed_repair
{
  pixel_rect area;    // where the result can differ
  int dx, dy;         // from a sample to its source
  double x, y, angle; // the source is turned around this destination point

  // source samples for a part of the area, without those outside the image
  pixel_rect source (pixel_rect part, pixel_rect frame) const;
};
std::optional<placed_repair> place (const retouch_stroke &s, pixel_rect frame);
// the input of a blur for its whole area
pixel_rect blur_area (const retouch_stroke &s, pixel_rect area,
                      const operation_frame &frame);

// a small image has fewer details than requested
int detail_layers (int requested, const operation_frame &frame);
// distance of the outer taps in samples. a detail below the sampling step has
// none
inline int
wavelet_step (int layer, double scale)
{
  return int ((1 << (layer - 1)) * scale);
}
}
