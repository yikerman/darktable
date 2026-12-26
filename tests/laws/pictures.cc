/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/laws/pictures.hpp"

#include <format>
#include <limits>
#include <numbers>

namespace dt::laws
{
static void
_each (pixel_rect r, int channels, const auto &visit)
{
  for (int y = r.y; y < r.y + r.height; ++y)
    for (int x = r.x; x < r.x + r.width; ++x)
      for (int c = 0; c < channels; ++c)
        visit (x, y, c);
}

image_buffer
noise (dice &d, pixel_rect r, sample_format format, sample_grid grid,
       float white, brightness light)
{
  auto image = image_buffer::allocate (r, format, grid);
  const int kind = d.below (3);
  const bool lab = format.model == color_model::lab,
             sensor = format.model == color_model::none;
  const auto color = [&] (int c)
    {
      const double v = d.between (0, 1);
      if (sensor)
        return white * (kind ? 1.1 * v - .05 : v);
      if (lab)
        return c ? 160 * v - 80 : kind ? 160 * v - 20 : 100 * v;
      if (kind == 2)
        return std::exp2 (12 * v - 8) * (d.one_in (8) ? -1 : 1);
      return kind ? 2.5 * v - .5 : v;
    };
  // as Lab the same light is 116 times its cube root
  const auto bright = [&] (double low, double high)
    {
      const auto v = std::pow (10, d.between (low, high));
      const auto scaled = lab ? 116 * std::cbrt (v) : sensor ? v * white : v;
      return scaled * (d.one_in (4) ? -1 : 1);
    };
  _each (r, image.channels (),
         [&] (int x, int y, int c)
           {
             if (c == 3)
               image (x, y, c) = float (d.between (0, 1));
             else if (light == brightness::common || !d.one_in (20))
               image (x, y, c) = float (color (c));
             else if (light == brightness::sun)
               image (x, y, c) = float (bright (4, 5));
             else
               image (x, y, c)
                   = float (std::clamp (bright (-9, 9), -1e9, 1e9));
           });
  // neutral ones are special to many operations, and so are black and white
  if (!sensor)
    _each (r, 1,
           [&] (int x, int y, int)
             {
               if (!d.one_in (8))
                 return;
               const float gray
                   = d.among ({ image (x, y, 0), image (x, y, 0),
                                image (x, y, 0), 0.f, lab ? 100.f : 1.f });
               for (int c = 0; c < 3; ++c)
                 image (x, y, c) = lab && c ? 0 : gray;
             });
  return image;
}

image_buffer
smooth (dice d, pixel_rect r, sample_format format, sample_grid grid)
{
  struct wave
  {
    double x, y, phase;
  };
  constexpr double turn = 2 * std::numbers::pi;
  std::array<std::array<wave, 3>, 4> waves;
  for (auto &channel : waves)
    for (auto &w : channel)
      w = { d.between (-turn / 96, turn / 96),
            d.between (-turn / 96, turn / 96), d.between (0, turn) };
  auto image = image_buffer::allocate (r, format, grid);
  _each (r, image.channels (),
         [&] (int x, int y, int c)
           {
             double v = .5;
             for (const auto &w : waves[c])
               v += .15
                    * std::sin (w.x * (x + .5) / grid.scale
                                + w.y * (y + .5) / grid.scale + w.phase);
             if (format.model == color_model::lab && c < 3)
               v = c == 0 ? 100 * v : 100 * v - 50;
             image (x, y, c) = float (v);
           });
  return image;
}

image_buffer
uniform (pixel_rect r, sample_format format, float level)
{
  auto image = image_buffer::allocate (r, format);
  const bool lab = format.model == color_model::lab;
  _each (r, image.channels (),
         [&] (int x, int y, int c)
           {
             image (x, y, c) = c == 3   ? .5f
                               : !lab   ? level * (1 - .1f * c)
                               : c == 0 ? level
                                        : 10.f;
           });
  return image;
}

image_buffer
halved (const image_buffer &image)
{
  // the cubic through four samples, halfway between the inner two
  constexpr double taps[]{ -.0625, .5625, .5625, -.0625 };
  const auto r = image.bounds ();
  auto grid = image.grid ();
  grid.scale /= 2;
  auto result
      = image_buffer::allocate ({ r.x / 2, r.y / 2, std::max (1, r.width / 2),
                                  std::max (1, r.height / 2) },
                                image.format (), grid);
  const auto in = result.bounds ();
  _each (in, image.channels (),
         [&] (int x, int y, int c)
           {
             const int left = r.x + 2 * (x - in.x) - 1,
                       top = r.y + 2 * (y - in.y) - 1;
             double sum = 0;
             for (int j = 0; j < 4; ++j)
               for (int i = 0; i < 4; ++i)
                 sum += taps[i] * taps[j]
                        * image (std::clamp (left + i, r.x, r.x + r.width - 1),
                                 std::clamp (top + j, r.y, r.y + r.height - 1),
                                 c);
             result (x, y, c) = float (sum);
           });
  return result;
}

image_buffer
replaced_outside (const image_buffer &image, pixel_rect kept, dice &d,
                  brightness light)
{
  auto result
      = noise (d, image.bounds (), image.format (), image.grid (), 1, light);
  _each (kept, image.channels (),
         [&] (int x, int y, int c) { result (x, y, c) = image (x, y, c); });
  return result;
}

image_buffer
spoiled (const image_buffer &image, dice &d)
{
  constexpr float inf = std::numeric_limits<float>::infinity (),
                  nan = std::numeric_limits<float>::quiet_NaN ();
  const int rare = d.among ({ 1, 10, 1000 });
  auto result = image_buffer::allocate (image.bounds (), image.format (),
                                        image.grid ());
  _each (image.bounds (), image.channels (),
         [&] (int x, int y, int c)
           {
             result (x, y, c)
                 = d.one_in (rare)
                       ? d.among ({ nan, -nan, inf, -inf, 1e30f, -1e30f })
                       : image (x, y, c);
           });
  return result;
}

float
largest (const image_buffer &image)
{
  float most = 0;
  _each (image.bounds (), image.channels (),
         [&] (int x, int y, int c)
           {
             const float size = std::abs (image (x, y, c));
             if (!(size <= most))
               most = std::isnan (size)
                          ? std::numeric_limits<float>::infinity ()
                          : size;
           });
  return most;
}

std::optional<std::string>
first_not_finite (const image_buffer &image)
{
  std::optional<std::string> found;
  _each (image.bounds (), image.channels (),
         [&] (int x, int y, int c)
           {
             if (!found && !std::isfinite (image (x, y, c)))
               found = std::format ("{} at {},{} channel {}", image (x, y, c),
                                    x, y, c);
           });
  return found;
}

static float
_relative (const image_buffer &expected, const image_buffer &actual, int x,
           int y, int c)
{
  const float a = expected (x, y, c), b = actual (x, y, c);
  if (a == b || (std::isnan (a) && std::isnan (b)))
    return 0;
  const float unit
      = c < 3 && expected.format ().model == color_model::lab ? 100 : 1;
  const float r = std::abs (a - b) / std::max (unit, std::abs (a));
  constexpr float most = std::numeric_limits<float>::max ();
  return r < most ? r : most;
}

sample_difference
difference (const image_buffer &expected, const image_buffer &actual,
            pixel_rect region)
{
  sample_difference worst;
  _each (region, expected.channels (),
         [&] (int x, int y, int c)
           {
             const float r = _relative (expected, actual, x, y, c);
             if (r > worst.relative)
               worst = { r, x, y, c, expected (x, y, c), actual (x, y, c) };
           });
  return worst;
}

float
most_differ_by (const image_buffer &expected, const image_buffer &actual,
                pixel_rect region)
{
  std::vector<float> all;
  _each (region, expected.channels (), [&] (int x, int y, int c)
           { all.push_back (_relative (expected, actual, x, y, c)); });
  const auto at = all.begin () + std::ptrdiff_t (all.size () * 95 / 100);
  std::ranges::nth_element (all, at);
  return *at;
}

std::string
describe (const sample_difference &d)
{
  return std::format ("{},{} channel {} is {} and not {}, a difference of {}",
                      d.x, d.y, d.c, d.actual, d.expected, d.relative);
}

std::string
describe (pixel_rect r)
{
  return std::format ("{}x{}+{}+{}", r.width, r.height, r.x, r.y);
}
}
