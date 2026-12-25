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
  const drawn_shape &shape;
  repair algorithm;
  int layer;
  float opacity;
  // the source is offset by a fraction of the full image and turned around
  // the center of the shape
  mask_point source;
  float angle;
  bool bilateral;
  float radius; // samples at full resolution
  std::array<float, 3> color;

  explicit retouch_stroke (const operation_record &entry);
};

struct retouch_settings
{
  std::vector<retouch_stroke> strokes; // refer to the shapes in the values
  int scales, merge;

  explicit retouch_settings (const operation_values &values);
};

struct retouch_view
{
  int layer;
  bool isolate, coverage, suppress;
  std::vector<float> levels; // black, gray and white, measured if empty

  explicit retouch_view (const operation_fields &fields);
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
                      pixel_rect frame, double scale);

// a small image has fewer details than requested
int detail_layers (int requested, pixel_rect frame, double scale);
// distance of the outer taps in samples. a detail below the sampling step has
// none
inline int
wavelet_step (int layer, double scale)
{
  return int ((1 << (layer - 1)) * scale);
}
}
