/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/coords.hpp"

#include <array>
#include <optional>
#include <variant>
#include <vector>

namespace dt
{
enum class guide
{
  input,
  candidate
};
enum class mask_channel
{
  gray,
  red,
  green,
  blue,
  hue,
  saturation,
  lightness,
  jz,
  cz,
  hz,
  lab_l,
  lab_a,
  lab_b,
  chroma,
  lab_hue
};

struct parametric
{
  guide from = guide::input;
  mask_channel component = mask_channel::gray;
  std::array<float, 4> limits{ 0, .25f, .75f, 1 };
  bool operator== (const parametric &) const = default;
};

// positions are fractions of the producer's full bounds. lengths use its
// short side, so a circle stays round even on a cropped or tiled image
struct mask_point
{
  float x, y;
  bool operator== (const mask_point &) const = default;
};

struct ellipse
{
  mask_point center;
  float rx, ry, angle = 0, border = 0;
  bool proportional = false;
  bool operator== (const ellipse &) const = default;
};

struct gradient
{
  mask_point center;
  float angle, width, curvature = 0;
  bool sigmoid = false;
  bool operator== (const gradient &) const = default;
};

struct mask_knot
{
  mask_point point;
  float radius, hardness = .75f, density = 1;
  std::optional<mask_point> in{}, out{};
  bool operator== (const mask_knot &) const = default;
};

struct stroke
{
  std::vector<mask_knot> knots;
  bool closed = false;
  bool operator== (const stroke &) const = default;
};

// geometry alone. a mask binds it to a producer, an operation can own it in a
// field
using drawn_shape = std::variant<ellipse, gradient, stroke>;

bool valid_shape (const drawn_shape &shape);

// the domain is the full image that the shape's fractions refer to
struct stroke_vertex
{
  float x, y, radius, hardness, density;
}; // in samples
std::vector<stroke_vertex> stroke_outline (const stroke &s, pixel_rect domain);
std::size_t stroke_vertices (const stroke &s, pixel_rect domain);
// every sample with coverage, if any lies inside the domain
std::optional<pixel_rect> shape_area (const drawn_shape &shape,
                                      pixel_rect domain);
// independent of resolution and of the part of the shape inside the domain
mask_point shape_center (const drawn_shape &shape, pixel_rect domain);
bool shape_covers (const drawn_shape &shape, pixel_rect domain, mask_point p);
void move_shape (drawn_shape &shape, float dx, float dy);
void scale_shape (drawn_shape &shape, pixel_rect domain, float factor);

struct refinement
{
  guide from = guide::input;
  float feather = 0, blur = 0, contrast = 0, brightness = 0, details = 0;
  bool feather_first = true;
  bool operator== (const refinement &) const = default;
};
}
