/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/crop/settings.h"
#include "runtime/cache.h"
#include "runtime/operation.h"
#include "runtime/tiles.h"
#include "session/automation/handlers.h"
#include "session/edit_session.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/operations.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <numbers>
#include <random>
#include <source_location>

using namespace dt;

namespace
{
using where = std::source_location;
enum
{
  cloned,
  healed,
  blurred,
  filled
};
constexpr int residual = 16;
constexpr sample_format rgba{ color_model::rgb, channel_role::alpha };
backend device = backend::cpu;

void
_check (bool good, where at = where::current ())
{
  if (good)
    return;
  std::fprintf (stderr, "line %u failed\n", at.line ());
  std::abort ();
}

void
_near (double value, double expected, double tolerance,
       where at = where::current ())
{
  if (std::abs (value - expected) <= tolerance)
    return;
  std::fprintf (stderr, "line %u: got %.9g, expected %.9g\n", at.line (),
                value, expected);
  std::abort ();
}

template <typename F>
void
_rejects (const F &run, where at = where::current ())
{
  try
    {
      run ();
    }
  catch (const std::invalid_argument &)
    {
      return;
    }
  _check (false, at);
}

image_buffer
_image (pixel_rect frame, const auto &value, double scale = 1)
{
  auto image = image_buffer::allocate (frame, rgba, { scale });
  for (int y = frame.y; y < frame.y + frame.height; ++y)
    for (int x = frame.x; x < frame.x + frame.width; ++x)
      for (int c = 0; c < 4; ++c)
        image (x, y, c) = value (x, y, c);
  return image;
}

// distinct at every sample, with negative and bright values
float
_texture (int x, int y, int c)
{
  if (c == 3)
    return ((x * 7 + y * 3) % 17) / 16.f;
  return std::fmod (std::abs (std::sin (x * 12.9898 + y * 78.233 + c * 37.719))
                        * 437.585,
                    1.)
             * 1.5f
         - .2f;
}

// an ellipse with a hard edge around a sample. the source is offset by whole
// samples
operation_record
_repair (int algorithm, pixel_rect frame, double x, double y, double radius,
         double dx = 0, double dy = 0, operation_fields more = {})
{
  const float side = std::min (frame.width, frame.height);
  operation_record r{ defaults (operation ("retouch").fields[0].record) };
  r.fields.at ("shape")
      = drawn_shape (ellipse{ { float ((x - frame.x + .5) / frame.width),
                                float ((y - frame.y + .5) / frame.height) },
                              float (radius / side),
                              float (radius / side) });
  r.fields.at ("algorithm") = std::int32_t (algorithm);
  r.fields.at ("source_x") = float (dx / frame.width);
  r.fields.at ("source_y") = float (dy / frame.height);
  for (auto &[key, value] : more)
    r.fields.at (key) = value;
  return r;
}

operation_values
_retouch (std::vector<operation_record> strokes, int scales = 0, int merge = 0,
          where at = where::current ())
{
  auto p = defaults ("retouch");
  p.fields.at ("strokes") = std::move (strokes);
  p.fields.at ("scales") = std::int32_t (scales);
  p.fields.at ("merge") = std::int32_t (merge);
  _check (valid_operation (p), at);
  return p;
}

operation_fields
_view (operation_fields changes)
{
  auto view = defaults (operation ("retouch").view->fields);
  for (auto &[key, value] : changes)
    view.at (key) = value;
  return view;
}

image_buffer
_apply (const image_buffer &input, const operation_values &p,
        std::optional<pixel_rect> frame = {},
        const operation_fields *view = nullptr)
{
  // the declared scratch has to be enough on its own
  const auto b = frame.value_or (input.bounds ());
  const auto size = input.raw ()->number_of_elements () / 4;
  const memory_budget pool (cases::scratch (p, size, b, input.grid ().scale)
                            + 4096);
  auto context = cases::context_of (input, b);
  const auto shown
      = view ? operation ("retouch").view->parse (*view) : std::nullopt;
  context.view = shown ? &*shown : nullptr;
  auto result = run_operation (input, present (bind_operation (p)), context,
                               device, pool);
  _check (result.stats.target == device);
  return result.pixels;
}

void
_same (const image_buffer &a, const image_buffer &b, pixel_rect area,
       double tolerance, where at = where::current ())
{
  for (int y = area.y; y < area.y + area.height; ++y)
    for (int x = area.x; x < area.x + area.width; ++x)
      for (int c = 0; c < 4; ++c)
        _near (a (x, y, c), b (x, y, c), tolerance, at);
}

// the only place that knows how a crop is authored
settings
_crop (float left, float top, float right, float bottom)
{
  return crop_settings{ left, top, right, bottom };
}

struct photograph
{
  pinned_source source{ std::array<std::uint8_t, 1>{ 4 } };
  edit root{};
  decoded_image original;

  photograph (const image_buffer &pixels, std::vector<settings> stack)
      : original{ source.id (), {}, pixels }
  {
    root.source = source.id ();
    for (auto &p : stack)
      root.stack.push_back (
          { instance_id{ std::int64_t (root.stack.size () + 1) },
            std::move (p) });
    auto &facts = original.facts;
    facts.decoder = image_decoder::tiff;
    facts.working = root.working;
    facts.full = facts.active = pixels.bounds ();
    facts.exif_orientation = 1;
  }

  request_ptr
  request (render_options options) const
  {
    revision_resources available;
    available.originals.emplace (source.id (), source);
    return capture_request (cases::valid (root), available,
                            std::move (options));
  }

  image_buffer
  render (render_options options, int width = 512, int height = 512,
          bool serial = false) const
  {
    const memory_budget pool (256u << 20);
    tile_stats stats;
    auto result
        = evaluate_tiled (request (std::move (options)), original, pool,
                          { width, height, serial, &stats, device });
    _check (!stats.retry_code);
    return result.pixels;
  }
};
}

static void
_order ()
{
  const pixel_rect frame{ 0, 0, 60, 40 };
  const auto input = _image (frame, _texture);
  // the first repair fills an area that is only the source of the second.
  // the crop shows nothing but the second
  const auto first = _repair (cloned, frame, 12, 20, 6, 30, 5),
             second = _repair (cloned, frame, 40, 10, 3, -28, 10);
  photograph photo (input, { _retouch ({ first, second }),
                             _crop (.6f, .125f, .75f, .375f) });
  const auto view = photo_bounds (photo.root, photo.original);
  _check (view == pixel_rect{ 0, 0, 9, 10 });
  for (const int edge : { 512, 4, 1 })
    {
      const auto shown = photo.render ({ view }, edge, edge);
      // crop starts at 36, 5
      for (int c = 0; c < 4; ++c)
        {
          const auto at = [&] (int x, int y)
            {
              return c == 3 ? input (x, y, 3)
                            : input (x - 28 + 30, y + 10 + 5, c);
            };
          for (int y = 8; y <= 12; ++y)
            for (int x = 38; x <= 42; ++x)
              _near (shown (x - 36, y - 5, c), at (x, y), 1e-6);
          _near (shown (0, 0, c), input (36, 5, c), 0);
        }
    }
  photo.root.stack[0].params = _retouch ({ second, first });
  _near (photo.render ({ view }) (4, 5, 0), input (12, 20, 0), 1e-6);
}

static void
_patches ()
{
  const pixel_rect frame{ -7, 11, 41, 33 };
  const auto input = _image (frame, _texture);
  {
    const auto out
        = _apply (input, _retouch ({ _repair (cloned, frame, 10, 25, 4, 8, -5,
                                              { { "opacity", .25f } }) }));
    _near (out (11, 24, 1), .75 * input (11, 24, 1) + .25 * input (19, 19, 1),
           1e-6);
    _near (out (11, 24, 3), input (11, 24, 3), 0);
    _near (out (16, 25, 1), input (16, 25, 1), 0);
  }
  {
    // samples without a source stay as they are
    const auto out = _apply (
        input, _retouch ({ _repair (cloned, frame, 28, 25, 6, 8, 0) }));
    _near (out (25, 25, 0), input (33, 25, 0), 0);
    _near (out (26, 25, 0), input (26, 25, 0), 0);
  }
  {
    const auto erase = _repair (filled, frame, 0, 20, 3, 0, 0,
                                { { "brightness", .5f }, { "red", 2.f } });
    const auto color = _repair (filled, frame, 20, 20, 3, 0, 0,
                                { { "brightness", .5f },
                                  { "red", 2.f },
                                  { "blue", -1.f },
                                  { "fill", 1 } });
    const auto out = _apply (input, _retouch ({ erase, color }));
    _near (out (1, 20, 0), .5, 1e-6);
    _near (out (20, 21, 0), 2.5, 1e-6);
    _near (out (20, 21, 1), .5, 1e-6);
    _near (out (20, 21, 2), -.5, 1e-6);
    _near (out (20, 21, 3), input (20, 21, 3), 0);
  }
  // half a turn maps c + q to c + d - q. the center belongs to the shape,
  // even if the image border cuts part of it off
  for (const double x : { 10., -5. })
    {
      const auto turned = _repair (cloned, frame, x, 25, 4, 9, 6,
                                   { { "angle", std::numbers::pi_v<float> } });
      const auto out = _apply (input, _retouch ({ turned }));
      _near (out (x + 2, 24, 2), input (x + 9 - 2, 25 + 6 + 1, 2), 2e-4);
      _near (out (x - 1, 27, 2), input (x + 9 + 1, 25 + 6 - 2, 2), 2e-4);
    }
  // a frame of one column has no pair of samples to interpolate
  const pixel_rect strip{ 0, 0, 1, 9 };
  const auto thin = _image (strip, _texture);
  const auto out = _apply (
      thin,
      _retouch ({ _repair (cloned, strip, 0, 2, 1, 0, 4,
                           { { "angle", std::numbers::pi_v<float> } }) }));
  _near (out (0, 2, 0), thin (0, 6, 0), 1e-5);
}

// solve the discrete Laplace equation for the difference to the source. known
// samples surround the shape, and the image border has no flux
static std::vector<double>
_solve (const image_buffer &in, int dx, int dy, int c, const auto &inside)
{
  const auto f = in.bounds ();
  std::vector<double> v (f.width * f.height);
  const auto at = [&] (int x, int y) -> double &
    { return v[(y - f.y) * f.width + x - f.x]; };
  const auto has = [&] (int x, int y)
    {
      const auto in_frame = [&] (int a, int b)
        {
          return a >= f.x && b >= f.y && a < f.x + f.width
                 && b < f.y + f.height;
        };
      return in_frame (x, y) && in_frame (x + dx, y + dy);
    };
  for (int y = f.y; y < f.y + f.height; ++y)
    for (int x = f.x; x < f.x + f.width; ++x)
      if (has (x, y))
        at (x, y) = in (x, y, c) - in (x + dx, y + dy, c);
  for (int i = 0; i < 4000; ++i)
    for (int y = f.y; y < f.y + f.height; ++y)
      for (int x = f.x; x < f.x + f.width; ++x)
        {
          if (!has (x, y) || !inside (x, y))
            continue;
          double sum = 0;
          int n = 0;
          for (const auto &[a, b] :
               { std::pair (x - 1, y), std::pair (x + 1, y),
                 std::pair (x, y - 1), std::pair (x, y + 1) })
            if (has (a, b))
              {
                sum += at (a, b);
                ++n;
              }
          at (x, y) = sum / n;
        }
  for (int y = f.y; y < f.y + f.height; ++y)
    for (int x = f.x; x < f.x + f.width; ++x)
      at (x, y) = has (x, y) && inside (x, y)
                      ? at (x, y) + in (x + dx, y + dy, c)
                      : in (x, y, c);
  return v;
}

static void
_healing ()
{
  // a flaw on a slope disappears when any other part of a slope heals it
  const pixel_rect frame{ 3, -5, 48, 32 };
  const auto slope = [] (int x, int y, int c)
    { return c == 3 ? .5f : .01f * x - .02f * y + .1f * c; };
  const auto flawed = _image (
      frame,
      [&] (int x, int y, int c)
        {
          return slope (x, y, c)
                 + (c < 3 && std::hypot (x - 20, y - 8) < 3 ? .7f : 0.f);
        });
  const auto clean = _apply (
      flawed, _retouch ({ _repair (healed, frame, 20, 8, 5, 14, 3) }));
  for (int y = 2; y < 15; ++y)
    for (int x = 12; x < 29; ++x)
      for (int c = 0; c < 4; ++c)
        _near (clean (x, y, c), slope (x, y, c), 2e-3);

  // the source and destination agree around the whole boundary, so Heal
  // and Clone both place the white sample halfway through the fade
  const auto spot
      = _image (frame, [] (int x, int y, int c)
                  { return c == 3 ? .5f : float (x == 34 && y == 14); });
  for (int how : { cloned, healed })
    for (bool linear : { false, true })
      {
        auto brush = _repair (how, frame, 20, 8, 4, 14, 3);
        const auto center
            = std::get<ellipse> (brush.get<drawn_shape> ("shape")).center;
        brush.fields.at ("shape") = drawn_shape (stroke{
            .knots = { { center, .125f, .5f } }, .linear_falloff = linear });
        const auto result = _apply (spot, _retouch ({ brush }));
        _near (result (20, 11, 0), linear ? .5f : .25f, 2e-3);
        _near (result (20, 11, 3), .5f, 0);
      }

  // the right border behaves as the others, for odd and even widths of the
  // area
  for (const int x : { 34, 35, 46, 47, 20 })
    for (const int width : { 47, 48 })
      {
        const pixel_rect f{ 0, 0, width, 24 };
        const auto input
            = _image (f, [] (int px, int py, int c)
                        { return .3f + .2f * _texture (px, py, c); });
        const auto out = _apply (
            input, _retouch ({ _repair (healed, f, x, 9, 4.3, -13, 6) }));
        for (int c = 0; c < 3; ++c)
          {
            const auto expected
                = _solve (input, -13, 6, c, [=] (int px, int py)
                            { return std::hypot (px - x, py - 9) <= 4.3; });
            for (int py = 0; py < 24; ++py)
              for (int px = 0; px < width; ++px)
                _near (out (px, py, c), expected[py * width + px], 3e-3);
          }
      }
}

static void
_blurring ()
{
  const pixel_rect frame{ 0, 0, 96, 64 };
  const auto input
      = _image (frame, [] (int x, int, int c)
                  { return c == 3 ? .25f : (x < 44 ? .2f : .8f) + .1f * c; });
  for (const int kind : { 0, 1 })
    {
      const auto blur = [&] (double radius)
        {
          return _apply (input,
                         _retouch ({ _repair (
                             blurred, frame, 44, 30, radius, 0, 0,
                             { { "radius", 3.f }, { "blur", kind } }) }));
        };
      // what lies outside a shape contributes to its blur, whatever its size
      const auto small = blur (2), large = blur (14);
      for (int x = 43; x <= 45; ++x)
        for (int c = 0; c < 4; ++c)
          _near (small (x, 30, c), large (x, 30, c), 2e-3);
      _near (small (41, 30, 0), input (41, 30, 0), 0);
      // the bilateral filter keeps a part of the edge
      if (kind)
        _check (large (43, 30, 0) > .23 && large (44, 30, 0) < .75
                && large (44, 30, 0) - large (43, 30, 0) > .2);
      else
        for (int x = 32; x <= 56; ++x)
          {
            // step response of Deriche's kernel a / 4 (1 + a |t|) exp(-a |t|)
            // with a = 1.695 / sigma
            const double t = 1.695 / 3 * std::abs (x - 43.5),
                         tail = std::exp (-t) * (2 + t) / 4;
            _near (large (x, 30, 0), x < 44 ? .2 + .6 * tail : .8 - .6 * tail,
                   .004);
          }
      const auto flat = _apply (
          _image (frame, [] (int, int, int) { return .4f; }),
          _retouch ({ _repair (blurred, frame, 90, 3, 9, 0, 0,
                               { { "radius", 7.f }, { "blur", kind } }) }));
      _near (flat (91, 2, 1), .4, 1e-4);
    }
}

// three taps at a distance, mirrored at the border
static double
_low (const auto &in, pixel_rect f, int step, int x, int y)
{
  const auto mirror = [] (int p, int first, int count)
    {
      const int last = first + count - 1;
      return p < first ? 2 * first - p : p > last ? 2 * last - p : p;
    };
  double sum = 0;
  for (int i = -1; i <= 1; ++i)
    for (int j = -1; j <= 1; ++j)
      sum += (2 - std::abs (i)) * (2 - std::abs (j)) / 16.
             * in (mirror (x + i * step, f.x, f.width),
                   mirror (y + j * step, f.y, f.height));
  return sum;
}

static void
_scales ()
{
  const pixel_rect frame{ 5, 3, 45, 39 };
  const auto input = _image (frame, _texture);
  const auto level = [&] (int c)
    {
      const auto l0
          = [&input, c] (int x, int y) { return double (input (x, y, c)); };
      const auto l1 = [=] (int x, int y) { return _low (l0, frame, 1, x, y); };
      const auto l2 = [=] (int x, int y) { return _low (l1, frame, 2, x, y); };
      return std::tuple (l0, l1, l2);
    };
  const auto erase = [&] (int layer)
    { return _repair (filled, frame, 8, 5, 9, 0, 0, { { "layer", layer } }); };
  _same (_apply (input, _retouch ({}, 6, 3)), input, frame, 2e-6);
  _same (_apply (input, _retouch ({ erase (3) }, 2)), input, frame, 2e-6);
  for (int c = 0; c < 3; ++c)
    {
      const auto [l0, l1, l2] = level (c);
      const double i = l0 (8, 6), a = l1 (8, 6), b = l2 (8, 6);
      const auto at = [&] (const operation_values &p)
        { return _apply (input, p) (8, 6, c); };
      _near (at (_retouch ({ erase (1) }, 2)), a, 2e-6);
      _near (at (_retouch ({ erase (2) }, 2)), i - a + b, 2e-6);
      // from the merged scale on, a repair acts on the sum of the details
      _near (at (_retouch ({ erase (2) }, 2, 1)), b, 2e-6);
      _near (at (_retouch ({ erase (2) }, 2, 2)), i - a + b, 2e-6);
      // the residual keeps its repairs when the number of scales changes
      _near (at (_retouch ({ erase (residual) }, 2)), i - b, 2e-6);
      _near (at (_retouch ({ erase (residual) }, 1)), i - a, 2e-6);
      _near (at (_retouch ({ erase (residual) }, 0)), 0, 2e-6);
      // 2^5 is the largest power below the short side of 39
      _near (at (_retouch ({ erase (residual) }, 15)),
             at (_retouch ({ erase (residual) }, 5)), 0);
      const auto rest = _view ({ { "layer", residual }, { "isolate", true } });
      _near (_apply (input, _retouch ({}, 2), {}, &rest) (30, 30, c),
             l2 (30, 30), 2e-6);
      // merging needs a detail to start from
      _near (at (_retouch ({ erase (2) }, 2, 7)), i - a + b, 2e-6);
    }
  // at half size the first detail vanishes and the second has the finest step
  const auto half = _image (frame, _texture, .5);
  const auto l0 = [&] (int x, int y) { return double (input (x, y, 0)); };
  _near (_apply (half, _retouch ({ erase (1) }, 2)) (8, 6, 0), l0 (8, 6),
         2e-6);
  _near (_apply (half, _retouch ({ erase (2) }, 2)) (8, 6, 0),
         _low (l0, frame, 1, 8, 6), 2e-6);
}

static std::vector<operation_record>
_many (pixel_rect f, unsigned seed, int count, int layers)
{
  std::mt19937 random (seed);
  const auto real = [&] (double low, double high)
    { return std::uniform_real_distribution<> (low, high) (random); };
  std::vector<operation_record> strokes;
  for (int i = 0; i < count; ++i)
    {
      const int layer = int (real (0, layers + 2));
      auto r = _repair (
          int (real (0, 3.5)), f, real (f.x - 2, f.x + f.width + 2),
          real (f.y - 2, f.y + f.height + 2), real (1, 5), real (-20, 20),
          real (-20, 20),
          { { "layer", layer > layers ? residual : layer },
            { "opacity", float (real (.3, 1)) },
            { "radius", float (real (.5, 2)) },
            { "blur", int (real (0, 2)) },
            { "angle", real (0, 1) < .3 ? float (real (-3, 3)) : 0.f } });
      if (i % 4 == 1)
        {
          const auto c
              = std::get<ellipse> (r.get<drawn_shape> ("shape")).center;
          stroke s{ { { { c.x, c.y }, .05f },
                      { { c.x + .1f, c.y - .05f }, .03f },
                      { { c.x + .05f, c.y + .1f }, .04f } },
                    i % 8 == 1 };
          if (s.closed)
            s.knots[0].out = mask_point{ c.x + .04f, c.y - .12f };
          r.fields.at ("shape") = drawn_shape (s);
        }
      strokes.push_back (std::move (r));
    }
  return strokes;
}

static void
_tiles ()
{
  const pixel_rect frame{ 0, 0, 70, 52 };
  const auto input = _image (frame, [] (int x, int y, int c)
                               { return .3f + .3f * _texture (x, y, c); });
  for (const unsigned seed : { 1u, 2u, 3u })
    {
      photograph photo (input, { _retouch (_many (frame, seed, 14, 3), 3,
                                           seed == 2 ? 2 : 0) });
      photo.root.stack[0].opacity = .75f;
      const auto whole = photo.render ({ frame }, 512, 512, true);
      _same (photo.render ({ frame }, 19, 23), whole, frame, 3e-5);
      const pixel_rect part{ 31, 17, 9, 6 };
      _same (photo.render ({ part }), whole, part, 3e-5);
    }

  // samples outside the declared region never reach the output
  std::mt19937 random (7);
  std::size_t smaller = 0;
  for (unsigned seed = 10; seed < 34; ++seed)
    {
      const auto p = _retouch (_many (frame, seed, 7, 2), seed % 3, 0);
      const pixel_rect output{ int (random () % 60), int (random () % 44), 7,
                               5 };
      const auto region = cases::needs (p, frame, output);
      _check (contains (frame, region) && contains (region, output));
      smaller += region != frame;
      const auto other = _image (frame,
                                 [&] (int x, int y, int c)
                                   {
                                     return contains (region, { x, y, 1, 1 })
                                                ? input (x, y, c)
                                                : -5.f;
                                   });
      _same (_apply (other, p), _apply (input, p), output, 1e-5);
      _same (_apply (input.crop (region), p, frame), _apply (input, p), output,
             3e-5);
    }
  _check (smaller > 12);

  // the size of a window does not limit the number of scales
  const auto deep = _retouch (
      { _repair (filled, frame, 3, 3, 2, 0, 0, { { "layer", 5 } }) }, 5);
  const auto corner = cases::needs (deep, frame, { 2, 2, 1, 1 });
  _check (corner == pixel_rect{ 0, 0, 34, 34 });
  _near (_apply (input.crop (corner), deep, frame) (2, 2, 0),
         _apply (input, deep) (2, 2, 0), 1e-5);
  _check (cases::needs (_retouch ({}, 5), frame, { 0, 0, 1, 1 })
          == pixel_rect{ 0, 0, 32, 32 });
  const auto shallow = _retouch (
      { _repair (filled, frame, 0, 0, 1, 0, 0, { { "layer", 5 } }) }, 5);
  _near (_apply (input.crop ({ 0, 0, 32, 32 }), shallow, frame) (0, 0, 0),
         _apply (input, shallow) (0, 0, 0), 1e-5);

  const auto fill = _retouch ({ _repair (filled, frame, 30, 30, 8) });
  _check (cases::needs (fill, frame, { 28, 28, 4, 4 })
          == pixel_rect{ 28, 28, 4, 4 });
  _check (
      cases::needs (_retouch ({ _repair (cloned, frame, 30, 30, 8, 20, 0) }),
                    frame, { 28, 28, 4, 4 })
      == pixel_rect{ 28, 28, 24, 4 });
}

static void
_views ()
{
  const pixel_rect frame{ 0, 0, 40, 30 };
  const auto input = _image (frame, _texture);
  photograph photo (
      input, { _retouch ({ _repair (filled, frame, 12, 12, 3, 0, 0,
                                    { { "opacity", .5f } }),
                           _repair (filled, frame, 28, 12, 3, 0, 0,
                                    { { "layer", 1 }, { "opacity", .5f } }) },
                         1),
               _crop (0, 0, .5f, 1) });
  photo.root.stack[0].opacity = .5f;
  const instance_id id{ 1 };
  const auto show = [&] (operation_fields changes,
                         std::optional<instance_id> through = instance_id{ 1 })
    {
      render_options o{ through ? frame : pixel_rect{ 0, 0, 20, 30 } };
      o.through = through;
      o.view = operation_view{ id, _view (std::move (changes)) };
      return o;
    };

  const auto off = photo.render (show ({ { "suppress", true } }));
  _same (off, input, frame, 2e-6);
  const auto tint = photo.render (show ({ { "coverage", true } }));
  _near (tint (12, 12, 0), .5 * .5 * input (12, 12, 0) + .5, 2e-6);
  _near (tint (12, 12, 2), .5 * .5 * input (12, 12, 2), 2e-6);
  _near (tint (12, 12, 3), input (12, 12, 3), 0);
  _near (tint (20, 12, 0), input (20, 12, 0), 2e-6);
  _near (photo.render (show ({ { "coverage", true }, { "layer", 1 } })) (
             28, 12, 1),
         .5
                 * (input (28, 12, 1)
                    - .5
                          * (input (28, 12, 1)
                             - _low ([&] (int x, int y)
                                       { return double (input (x, y, 1)); },
                                     frame, 1, 28, 12)))
             + .5,
         2e-6);
  // the rest of the stack still applies to a view
  _near (photo.render (show ({ { "coverage", true } }, {})) (12, 12, 0),
         tint (12, 12, 0), 0);

  // black, gray and white bound the lightness of a detail. they are measured
  // over the whole frame if they are not given
  const auto gray
      = _image (frame, [] (int x, int y, int c)
                  { return c == 3 ? 1.f : .3f + .3f * _texture (x, y, 0); });
  photograph pattern (gray, { _retouch ({}, 2) });
  const auto lightness = [] (double y)
    { return y > 216. / 24389 ? 116 * std::cbrt (y) - 16 : y * 24389 / 27; };
  const auto luminance = [] (double l)
    { return l > 8 ? std::pow ((l + 16) / 116, 3) : l * 27 / 24389; };
  const auto l0 = [&] (int x, int y) { return double (gray (x, y, 0)); };
  const auto l1 = [&] (int x, int y) { return _low (l0, frame, 1, x, y); };
  const auto l2 = [&] (int x, int y) { return _low (l1, frame, 2, x, y); };
  for (const bool merged : { false, true })
    {
      pattern.root.stack[0].params.fields.at ("merge") = std::int32_t (merged);
      const auto detail = [&] (int x, int y)
        {
          return lightness ((merged ? l0 (x, y) : l1 (x, y)) - l2 (x, y))
                 / 100;
        };
      double low = INFINITY, high = -INFINITY, mean = 0;
      for (int y = 0; y < frame.height; ++y)
        for (int x = 0; x < frame.width; ++x)
          {
            low = std::min (low, detail (x, y));
            high = std::max (high, detail (x, y));
            mean += detail (x, y) / (frame.width * frame.height);
          }
      for (const auto &levels :
           { std::vector<float>{ -1, .2f, 1 }, std::vector<float>{} })
        {
          const double black = levels.empty () ? low : -1,
                       white = levels.empty () ? high : 1,
                       middle = levels.empty () ? mean : .2;
          const double half = (white - black) / 2,
                       gamma = std::pow (10, (middle - black - half) / half);
          auto options = show (
              { { "layer", 2 }, { "isolate", true }, { "levels", levels } });
          options.region = { 17, 9, 6, 5 };
          const auto stretched = pattern.render (options, 2, 2);
          _same (_apply (gray, pattern.root.stack[0].params, {},
                         &options.view->fields),
                 stretched, options.region, 1e-3);
          for (int y = 9; y < 14; ++y)
            for (int x = 17; x < 23; ++x)
              _near (
                  stretched (x, y, 1),
                  luminance (100
                             * std::pow (std::max (0., detail (x, y) - black)
                                             / (white - black),
                                         gamma)),
                  3e-3);
        }
    }

  const auto key = [&] (const render_options &o)
    { return make_cache_key (*photo.request (o), photo.original); };
  auto plain = show ({});
  plain.view.reset ();
  _check (!(key (plain) == key (show ({})))
          && !(key (show ({})) == key (show ({ { "layer", 1 } })))
          && key (show ({})) == key (show ({})));
  _rejects ([&] { photo.request (show ({ { "layer", 17 } })); });
  auto wrong = show ({});
  wrong.view->id = instance_id{ 2 };
  _rejects ([&] { photo.request (wrong); });
  wrong = show ({});
  wrong.purpose = render_purpose::export_file;
  _rejects ([&] { photo.request (wrong); });
  photo.root.stack[0].enabled = false;
  _rejects ([&] { photo.request (show ({})); });
}

static void
_state ()
{
  const pixel_rect frame{ 0, 0, 40, 30 };
  photograph photo (_image (frame, _texture),
                    { _retouch (_many (frame, 5, 9, 4), 4, 2) });
  const auto saved = encode_edit (cases::valid (photo.root));
  _check (*decode_edit (saved) == photo.root);

  // undo restores the shape together with its algorithm and its place in the
  // order
  edit_session session (cases::valid (photo.root));
  auto next = photo.root;
  auto &list = std::get<std::vector<operation_record>> (
      next.stack[0].params.fields.at ("strokes"));
  std::rotate (list.begin (), list.begin () + 3, list.end ());
  list.pop_back ();
  move_shape (std::get<drawn_shape> (list[0].fields.at ("shape")), .1f, 0);
  _check (next != photo.root
          && session.apply (cases::valid (next)) == edit_result::changed);
  _check (session.undo () && *session.current () == photo.root
          && session.redo () && *session.current () == next);
  _check (*decode_edit (encode_edit (session.current ())) == next);

  auto p = _retouch ({ _repair (healed, frame, 5, 5, 2) }, 3, 3);
  const auto invalid = [&] (const char *key, field_value value, bool entry)
    {
      auto bad = p;
      auto &fields = entry ? std::get<std::vector<operation_record>> (
                                 bad.fields.at ("strokes"))[0]
                                 .fields
                           : bad.fields;
      fields[key] = std::move (value);
      _check (!valid_operation (bad));
    };
  invalid ("layer", 17, true);
  invalid ("algorithm", 4, true);
  invalid ("layer", 1.f, true);
  invalid ("extra", 1.f, true);
  invalid ("shape", drawn_shape (ellipse{ { 0, 0 }, -1, 1 }), true);
  invalid ("shape", drawn_shape (stroke{}), true);
  invalid ("scales", 16, false);
  // entries hold no assets, which nothing would keep in the catalog
  invalid ("asset", std::optional<asset_id>{}, true);

  // scripts read and write the same values
  using namespace dt::automation;
  const auto described = describe (settings (p));
  const auto &fields = *described.as<record> ();
  _check (patch (default_settings ("retouch"), fields) == p);
  const auto &entry
      = *fields.at ("strokes").as<automation::list> ()->at (0).as<record> ();
  _check (*entry.at ("algorithm").as<std::string> () == "heal");
  _check (*entry.at ("shape").as<record> ()->at ("shape").as<std::string> ()
          == "ellipse");
  const stroke path{
    { { { .1f, .2f }, .01f, .5f, .75f, mask_point{ .1f, .3f }, {} },
      { { .4f, .2f }, 0 },
      { { .3f, .5f }, 0 } },
    true
  };
  std::get<std::vector<operation_record>> (p.fields.at ("strokes"))[0]
      .fields.at ("shape") = drawn_shape (path);
  const auto again = describe (settings (p));
  _check (patch (default_settings ("retouch"), *again.as<record> ()) == p);
  auto &strokes
      = std::get<std::vector<operation_record>> (p.fields.at ("strokes"));
  for (bool linear : { false, true })
    {
      auto dot = strokes.front ();
      dot.fields.at ("shape") = drawn_shape (stroke{
          .knots = { path.knots.front () }, .linear_falloff = linear });
      strokes.push_back (std::move (dot));
    }
  auto mixed = *describe (p).as<record> ();
  auto &entries = std::get<automation::list> (mixed.at ("strokes"));
  const auto shape_of = [&] (std::size_t index) -> record &
    {
      return std::get<record> (
          std::get<record> (entries.at (index)).at ("shape"));
    };
  _check (!shape_of (0).contains ("linear_falloff")
          && !shape_of (1).contains ("linear_falloff")
          && *shape_of (2).at ("linear_falloff").as<bool> ());
  mixed.at ("scales") = 4;
  p.fields.at ("scales") = 4;
  _check (patch (default_settings ("retouch"), mixed) == p);
  const auto refused = [&] (record shape)
    {
      try
        {
          patch (default_settings ("retouch"),
                 { { "strokes", automation::list{ record{
                                    { "shape", std::move (shape) } } } } });
        }
      catch (const rejection &)
        {
          return true;
        }
      return false;
    };
  shape_of (0).emplace ("linear_falloff", true);
  _check (refused (shape_of (0)) && refused ({ { "shape", "square" } })
          && refused ({ { "shape", "ellipse" }, { "size", 2. } })
          && refused ({ { "shape", "ellipse" }, { "rx", -1. } }));
  const auto schema = operation_schema ("retouch");
  const auto &listed
      = *schema.as<record> ()->at ("fields").as<automation::list> ();
  _check (listed.at (0)
              .as<record> ()
              ->at ("entries")
              .as<automation::list> ()
              ->size ()
          == 14);
}

int
main (int argc, char **argv)
{
  if (argc > 1)
    device = std::string_view (argv[1]) == "vulkan" ? backend::vulkan
                                                    : backend::opencl;
  _order ();
  _patches ();
  _healing ();
  _blurring ();
  _scales ();
  _tiles ();
  _views ();
  _state ();
}
