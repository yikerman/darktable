/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ir/edit_binding.h"

#include <complex>

namespace dt::ops
{
using warp_point = std::complex<float>;

enum class warp_segment
{
  start,
  line,
  curve
};
enum class warp_mode
{
  linear,
  grow,
  shrink
};
enum class warp_joint
{
  cusp,
  smooth,
  symmetrical,
  autosmooth
};

// all distances are fractions of the longer side. the radius and
// strength handles are relative to the knot, the Bezier controls absolute
struct warp_node
{
  warp_segment segment = warp_segment::start;
  warp_mode mode = warp_mode::linear;
  warp_joint joint = warp_joint::autosmooth;
  warp_point point{}, radius{ .05f, 0 }, strength{ .025f, 0 }, first{},
      second{};
  float center = .5f, feather = .75f;
  control_space coordinates = control_space::input;
  warp_node mapped (const std::function<pixel_point (pixel_point)> &map) const;
  bool operator== (const warp_node &) const = default;
};

struct liquify_settings
{
  static constexpr auto name = "liquify";
  static constexpr std::size_t limit = 100;
  std::vector<warp_node> nodes{};
  liquify_settings in (control_space to, const control_projection &path) const;
  bool operator== (const liquify_settings &) const = default;
};

warp_node mix_warps (const warp_node &a, const warp_node &b,
                     warp_point position, float t);
warp_point curve_point (warp_point start, const warp_node &end, float t);
void warp_stamps (const liquify_settings &p,
                  const std::function<void (const warp_node &, bool)> &emit);

struct warp_stamp
{
  static constexpr int oversample = 10;
  int x, y, radius;
  warp_point translation;
  float radial, center, feather;

  int
  length () const
  {
    return radius * oversample;
  }
  float weight (int index) const;
};

std::vector<warp_stamp> warp_map (const liquify_settings &p, input_area frame,
                                  output_area window);
}
