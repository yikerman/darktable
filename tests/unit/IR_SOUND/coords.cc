/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "core/grid.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <source_location>

using namespace dt;
using space::input, space::output, space::sensor, space::shown;

// coordinates of two stages never meet, and a stage is never made up
template <class A, class B>
concept converts = requires (void (*f) (B), A a) { f (a); };
template <class A, class B>
concept assigns = requires (A a, B b) { a = b; };
template <class A, class B>
concept composes = requires (A a, B b) { a | b; };
template <class A, class B>
concept intersects = requires (A a, B b) { intersection (a, b); };

static_assert (converts<point_in<input>, pixel_point>
               && converts<rect_in<shown>, pixel_rect>);
static_assert (!converts<pixel_point, point_in<input>>
               && !converts<pixel_rect, rect_in<input>>);
static_assert (!converts<point_in<input>, point_in<output>>
               && !converts<point_in<output>, point_in<input>>
               && !converts<point_in<sensor>, point_in<shown>>);
static_assert (!assigns<point_in<input>, point_in<output>>
               && !assigns<rect_in<sensor>, rect_in<input>>
               && !assigns<rect_in<input>, pixel_rect>);
static_assert (intersects<rect_in<input>, rect_in<input>>
               && !intersects<rect_in<input>, rect_in<output>>
               && !intersects<rect_in<input>, pixel_rect>);
static_assert (
    composes<transform<input, output>, transform<input, output>>
    && composes<transform<sensor, input>, transform<input, shown>>
    && !composes<transform<input, shown>, transform<input, output>>
    && !composes<transform<sensor, output>, transform<sensor, output>>);

// the samples of a temporary would be gone before their first use
template <class Buffer>
concept gives_raw = requires (Buffer b) { static_cast<Buffer &&> (b).raw (); };
template <class Buffer>
concept gives_samples
    = requires (Buffer b) { static_cast<Buffer &&> (b).samples (); };
static_assert (gives_raw<image_buffer &> && gives_raw<const image_buffer &>
               && !gives_raw<image_buffer &&>
               && !gives_raw<const image_buffer &&>);
static_assert (gives_samples<image_buffer &>
               && gives_samples<const image_buffer &>
               && !gives_samples<image_buffer &&>
               && !gives_samples<const image_buffer &&>);

static void
_check (bool good, std::source_location at = std::source_location::current ())
{
  if (good)
    return;
  std::fprintf (stderr, "line %u failed\n", at.line ());
  std::exit (1);
}

template <class S>
static bool
_near (point_in<S> a, point_in<S> b)
{
  return std::abs (a.x - b.x) < 1e-9 && std::abs (a.y - b.y) < 1e-9;
}

int
main ()
{
  const rect_in<input> frame{ 3, -2, 40, 30 };
  const transform<input, output> squeeze{
    { 0, 0, 20, 90 },
    [] (point_in<input> p)
      { return point_in<output>{ (p.x - 3) / 2, 3 * (p.y + 2) }; },
    [] (point_in<output> p)
      { return point_in<input>{ 2 * p.x + 3, p.y / 3 - 2 }; }
  };
  const transform<input, output> turn{
    { 0, 0, 90, 20 },
    [] (point_in<input> p) { return point_in<output>{ p.y, 19 - p.x }; },
    [] (point_in<output> p) { return point_in<input>{ 19 - p.y, p.x }; }
  };
  const transform<input, output> bend{
    { 0, 0, 90, 24 },
    [] (point_in<input> p)
      { return point_in<output>{ p.x, p.y + 2 + 2 * std::sin (p.x / 7) }; },
    [] (point_in<output> p)
      { return point_in<input>{ p.x, p.y - 2 - 2 * std::sin (p.x / 7) }; }
  };
  const transform<input, shown> zoom
      = grid_map ({ 0, 0, 90, 24 }, 1, { .5, 3, 1 });

  const auto left = ((squeeze | turn) | bend) | zoom,
             right = squeeze | (turn | (bend | zoom)),
             none = unchanged (frame) | right;
  _check (left.bounds == zoom.bounds && right.bounds == zoom.bounds);
  std::mt19937 random (3);
  std::uniform_real_distribution<double> place (-60, 60);
  for (int i = 0; i < 1000; ++i)
    {
      const point_in<input> p{ place (random), place (random) };
      const auto q = left.forward (p);
      // composition is associative, unchanged() is its identity, and the
      // inverse of a composition is the reversed composition of the inverses
      _check (_near (q, right.forward (p)) && _near (q, none.forward (p)));
      _check (_near (q, zoom.forward (next (bend.forward (next (
                            turn.forward (next (squeeze.forward (p)))))))));
      _check (_near (left.reverse (q), p) && _near (none.reverse (q), p));
    }

  // every sample that a window shows comes from its source area, and a larger
  // window never needs less
  std::uniform_int_distribution<int> column (0, 80), row (0, 20), size (1, 9);
  const rect_in<input> before{ 0, 0, 90, 20 };
  for (int i = 0; i < 300; ++i)
    {
      const rect_in<output> window{ column (random), row (random),
                                    size (random), size (random) };
      const auto area = source_area (bend, before, window, 1);
      _check (contains (before, area));
      for (int y = window.y; y < window.y + window.height; ++y)
        for (int x = window.x; x < window.x + window.width; ++x)
          {
            const auto p = bend.reverse ({ double (x), double (y) });
            // both taps of a linear interpolation
            for (const double tap : { std::floor (p.y), std::ceil (p.y) })
              if (tap >= 0 && tap < 20)
                _check (contains (area, { x, int (tap), 1, 1 }));
          }
      const auto wider = grown (window, 2, bend.bounds);
      _check (contains (source_area (bend, before, wider, 1), area));
    }
  // a crop of whole samples needs exactly what it shows
  const transform<input, output> cut{
    { 0, 0, 9, 8 },
    [] (point_in<input> p) { return point_in<output>{ p.x - 10, p.y - 4 }; },
    [] (point_in<output> p) { return point_in<input>{ p.x + 10, p.y + 4 }; }
  };
  _check (source_area (cut, before, { 2, 3, 4, 5 })
          == rect_in<input>{ 12, 7, 4, 5 });
}
