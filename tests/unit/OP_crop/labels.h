/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "runtime/cache.h"
#include "runtime/tiles.h"
#include "tests/unit/support/operations.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <source_location>

namespace dt::cases
{
inline void
check (bool valid, std::source_location at = std::source_location::current ())
{
  if (valid)
    return;
  std::fprintf (stderr, "failed at %s:%u\n", at.file_name (), at.line ());
  std::exit (1);
}

inline bool
rejects (auto action)
{
  try
    {
      action ();
    }
  catch (const std::invalid_argument &)
    {
      return true;
    }
  return false;
}

// every sample names its place, so a picture shows where its samples came from
inline float
label (int x, int y)
{
  return float (1 + x + 100 * y);
}

struct labels
{
  pinned_source source{ std::array<std::uint8_t, 1>{ 7 } };
  revision_resources resources;
  decoded_image image;

  explicit labels (int width, int height, double scale = 1)
      : image (numbered (source.id (), width, height, scale))
  {
    resources.originals.emplace (source.id (), source);
  }

  edit
  photo (std::vector<instance> stack) const
  {
    edit e{};
    e.source = source.id ();
    e.stack = std::move (stack);
    return e;
  }

  request_ptr
  request (const edit &e, render_options options = {}) const
  {
    if (options.region == pixel_rect{})
      options.region = photo_bounds (e, image, options);
    return capture_request (std::make_shared<const edit> (e), resources,
                            std::move (options));
  }

  evaluated_image
  render (const edit &e, render_options options = {}) const
  {
    return evaluate_photo (request (e, std::move (options)), image);
  }

private:
  static decoded_image
  numbered (source_id id, int width, int height, double scale)
  {
    const pixel_rect frame{ 0, 0, width, height };
    auto rgb = image_buffer::allocate (
        frame, { color_model::rgb, channel_role::alpha }, { scale });
    for (int y = 0; y < height; ++y)
      for (int x = 0; x < width; ++x)
        for (int c = 0; c < 4; ++c)
          rgb (x, y, c) = c == 3 ? .5f : label (x, y) * (c + 1);
    input_facts facts{};
    facts.decoder = image_decoder::tiff;
    facts.full = facts.active = frame;
    facts.working = DT_COLORSPACE_LIN_REC709;
    return { id, facts, rgb };
  }
};

inline bool
same (const image_buffer &a, const image_buffer &b, float tolerance = 1e-3f)
{
  if (a.bounds () != b.bounds () || a.grid () != b.grid ()
      || a.format () != b.format ())
    return false;
  const auto u = a.samples (), v = b.samples ();
  for (int y = 0; y < u.extent (0); ++y)
    for (int x = 0; x < u.extent (1); ++x)
      for (int c = 0; c < u.extent (2); ++c)
        if (!(std::abs (u[y, x, c] - v[y, x, c]) <= tolerance))
          return false;
  return true;
}

// what every change of frame promises to the code around it. labels are linear
// in the place, so a picture that interpolates between samples shows the label
// of exactly the place that the geometry names
inline void
check_geometry (const operation_values &op, const labels &photo)
{
  const auto &spec = operation (op.name);
  const auto bound = present (bind_operation (op));
  check (spec.geometry && spec.needs);
  const auto &image = photo.image.rgb ();
  auto context = context_of (image);
  const auto frame = context.frame.bounds;
  const auto change = bound.geometry (context.frame);
  const auto output = change.bounds;
  const memory_budget pool (1 << 20);
  context.window = output;
  const auto run = [&] (const image_buffer &in)
    { return run_operation (in, bound, context, backend::cpu, pool).pixels; };
  const auto picture = run (image);
  check (picture.bounds () == output
         && picture.grid ().scale == image.grid ().scale);

  auto plane = image_buffer::allocate (
      frame, { color_model::none, channel_role::coverage }, image.grid ());
  for (int y = 0; y < frame.height; ++y)
    for (int x = 0; x < frame.width; ++x)
      plane (x, y) = label (x, y) / 4096;
  const auto mask = run (plane);
  check (mask.bounds () == output && mask.format () == plane.format ());

  int inside = 0;
  for (int v = output.y; v < output.y + output.height; ++v)
    for (int u = output.x; u < output.x + output.width; ++u)
      {
        const point_in<space::output> q{ double (u), double (v) };
        const auto p = change.reverse (q);
        const auto back = change.forward (p);
        check (std::abs (back.x - q.x) < 1e-6
               && std::abs (back.y - q.y) < 1e-6);
        if (p.x < 0 || p.y < 0 || p.x > frame.width - 1
            || p.y > frame.height - 1)
          {
            // a mask has no color of its own beside the photograph
            if (p.x <= -1 || p.y <= -1 || p.x >= frame.width
                || p.y >= frame.height)
              check (mask (u, v) == 0);
            continue;
          }
        ++inside;
        const auto expected = 1 + p.x + 100 * p.y;
        check (std::abs (picture (u, v) - expected) < 2e-3
               && std::abs (mask (u, v) * 4096 - expected) < 2e-3);
      }
  check (inside);

  // samples outside the stated needs never reach the window
  for (const auto &window :
       { output_area{ output.x, output.y, 1, 1 },
         { output.x + output.width / 2, output.y + output.height / 3, 3, 2 },
         { output.x, output.y + output.height - 2, output.width, 2 } })
    {
      const auto part = intersection (output, window).value ();
      const auto source = bound.needs (context.frame, part);
      check (contains (frame, source));
      context.window = part;
      check (same (run (image.crop (source)), picture.crop (part))
             && same (run (plane.crop (source)), mask.crop (part)));
      context.window = output;
    }
}
}
