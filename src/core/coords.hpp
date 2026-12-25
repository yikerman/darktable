/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <optional>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace dt
{
// the stages whose coordinates must never be mixed
namespace space
{
struct sensor; // the lattice of the file, before orientation
struct input;  // what one operation reads
struct output; // what the same operation gives, the input of the next one
struct shown;  // the requested picture after resampling
}

template <class S>
concept coordinate_space
    = std::is_same_v<S, space::sensor> || std::is_same_v<S, space::input>
      || std::is_same_v<S, space::output> || std::is_same_v<S, space::shown>;

// integers are sample centers. without a space it is the plain coordinate of
// a buffer or a widget. a space is only gained with tag(), and only lost or
// kept without
template <class Space = void> struct point_in
{
  double x, y;

  constexpr
  operator point_in<> () const
    requires coordinate_space<Space>
  {
    return { x, y };
  }
  bool operator== (const point_in &) const = default;
};

template <class Space = void> struct rect_in
{
  int x, y, width, height;

  constexpr void
  validate () const
  {
    if (width <= 0 || height <= 0 || x > INT_MAX - width
        || y > INT_MAX - height)
      throw std::invalid_argument ("invalid image bounds");
  }

  constexpr
  operator rect_in<> () const
    requires coordinate_space<Space>
  {
    return { x, y, width, height };
  }
  bool operator== (const rect_in &) const = default;
};

using pixel_point = point_in<>;
using pixel_rect = rect_in<>;

template <coordinate_space Space>
constexpr point_in<Space>
tag (point_in<> p)
{
  return { p.x, p.y };
}

template <coordinate_space Space>
constexpr rect_in<Space>
tag (rect_in<> r)
{
  return { r.x, r.y, r.width, r.height };
}

// the next operation reads what the last one gave
constexpr point_in<space::input>
next (point_in<space::output> p)
{
  return { p.x, p.y };
}

constexpr rect_in<space::input>
next (rect_in<space::output> r)
{
  return { r.x, r.y, r.width, r.height };
}

template <class Space>
constexpr std::optional<rect_in<Space>>
intersection (rect_in<Space> a, std::type_identity_t<rect_in<Space>> b)
{
  a.validate ();
  b.validate ();
  const auto x = std::max (a.x, b.x), y = std::max (a.y, b.y);
  const auto r = std::min (a.x + a.width, b.x + b.width),
             d = std::min (a.y + a.height, b.y + b.height);
  if (r <= x || d <= y)
    return {};
  return rect_in<Space>{ x, y, r - x, d - y };
}

template <class Space>
constexpr bool
contains (rect_in<Space> outer, std::type_identity_t<rect_in<Space>> inner)
{
  return intersection (outer, inner) == inner;
}

// smallest rectangle around both
template <class Space>
constexpr rect_in<Space>
hull (rect_in<Space> a, std::type_identity_t<rect_in<Space>> b)
{
  const auto x = std::min (a.x, b.x), y = std::min (a.y, b.y);
  return { x, y, std::max (a.x + a.width, b.x + b.width) - x,
           std::max (a.y + a.height, b.y + b.height) - y };
}

// a rectangle inside the frame, enlarged on every side as far as the frame
// allows
template <class Space>
constexpr rect_in<Space>
grown (rect_in<Space> r, std::int64_t radius,
       std::type_identity_t<rect_in<Space>> frame)
{
  const auto x = std::max<std::int64_t> (frame.x, r.x - radius),
             y = std::max<std::int64_t> (frame.y, r.y - radius);
  const auto right
      = std::min<std::int64_t> (frame.x + frame.width, r.x + r.width + radius);
  const auto bottom = std::min<std::int64_t> (frame.y + frame.height,
                                              r.y + r.height + radius);
  return { int (x), int (y), int (right - x), int (bottom - y) };
}

// how one frame becomes another. both functions are continuous.
// law: forward(reverse(q)) == q for each point q of the new frame. so reverse
// takes no two of them to one place, and the edge of a window encloses the
// source of everything inside it
template <coordinate_space From, coordinate_space To> struct transform
{
  rect_in<To> bounds; // the complete new frame
  std::function<point_in<To> (point_in<From>)> forward;
  std::function<point_in<From> (point_in<To>)> reverse;
};

template <class From, class Between, class To>
transform<From, To>
operator| (transform<From, Between> first, transform<Between, To> second)
{
  return { second.bounds,
           [a = std::move (first.forward),
            b = second.forward] (point_in<From> p) { return b (a (p)); },
           [a = std::move (first.reverse), b = second.reverse] (point_in<To> p)
             { return a (b (p)); } };
}

// the next operation reads what the last one gave
template <class From, class To>
transform<From, To>
operator| (transform<From, space::output> first,
           transform<space::input, To> second)
{
  return std::move (first)
         | transform<space::output, To>{
             second.bounds,
             [f = std::move (second.forward)] (point_in<space::output> p)
               { return f (next (p)); },
             [f = std::move (second.reverse)] (point_in<To> p)
               { return tag<space::output> (f (p)); }
           };
}

// the frame of an operation that changes samples and not their places
template <coordinate_space To = space::output>
transform<space::input, To>
unchanged (rect_in<space::input> frame)
{
  return { tag<To> (frame),
           [] (point_in<space::input> p) { return tag<To> (p); },
           [] (point_in<To> p) { return tag<space::input> (p); } };
}

// the part of a frame that a window of its transform shows, and as many more
// samples as an interpolation reaches. a window beside the picture still
// receives the nearest sample. it follows the edge of the window sample by
// sample, so a curved transform needs a reach of at least one. it relies on
// the law above: where reverse can fold, as with a strong liquify, samples
// inside the window can come from elsewhere, and the operation has to state
// its needs itself
template <class From, class To>
rect_in<From>
source_area (const transform<From, To> &change, rect_in<From> frame,
             rect_in<To> window, int reach = 0)
{
  double x0 = INFINITY, y0 = INFINITY, x1 = -INFINITY, y1 = -INFINITY;
  const auto include = [&] (double x, double y)
    {
      const auto p = change.reverse ({ x, y });
      x0 = std::min (x0, p.x);
      y0 = std::min (y0, p.y);
      x1 = std::max (x1, p.x);
      y1 = std::max (y1, p.y);
    };
  const double left = window.x - .5, top = window.y - .5;
  for (int i = 0; i <= window.width; ++i)
    for (const int j : { 0, window.height })
      include (left + i, top + j);
  for (int j = 0; j <= window.height; ++j)
    for (const int i : { 0, window.width })
      include (left + i, top + j);
  const auto from = [=] (double edge, int start, int extent)
    {
      return int (std::clamp<double> (std::floor (edge + .5 - reach), start,
                                      start + extent - 1.));
    };
  const auto to = [=] (double edge, int first, int end)
    {
      return int (
          std::clamp<double> (std::ceil (edge + .5 + reach), first + 1., end));
    };
  const int x = from (x0, frame.x, frame.width),
            y = from (y0, frame.y, frame.height);
  return { x, y, to (x1, x, frame.x + frame.width) - x,
           to (y1, y, frame.y + frame.height) - y };
}
}
