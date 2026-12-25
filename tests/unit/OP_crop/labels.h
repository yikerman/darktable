/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "runtime/cache.h"
#include "runtime/operation.h"
#include "runtime/support.h"
#include "runtime/tiles.h"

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
same (const image_buffer &a, const image_buffer &b)
{
  if (a.bounds () != b.bounds () || a.grid () != b.grid ()
      || a.format () != b.format ())
    return false;
  const auto r = a.bounds ();
  for (int c = 0; c < a.channels (); ++c)
    for (int y = r.y; y < r.y + r.height; ++y)
      for (int x = r.x; x < r.x + r.width; ++x)
        if (std::abs (a (x, y, c) - b (x, y, c)) > 1e-3f)
          return false;
  return true;
}

// what every change of frame promises to the code around it
inline void
check_geometry (const operation_values &op, const labels &photo)
{
  const auto &geometry = *operation (op.name).geometry;
  check (!operation (op.name).blend && valid_operation (op));
  const auto input = photo.image.rgb ().bounds ();
  const auto output = geometry.bounds (op, input);
  const operation_context context{ .params = op,
                                   .domain = input,
                                   .working = DT_COLORSPACE_LIN_REC709,
                                   .output = output };
  const auto picture = run_operation (photo.image.rgb (), context,
                                      backend::cpu, memory_budget (1 << 20))
                           .pixels;
  check (picture.bounds () == output
         && picture.grid ().scale == photo.image.rgb ().grid ().scale);

  for (const auto p : { pixel_point{ -3.25, 1.5 }, { 0, 0 }, { 7.75, 100 } })
    {
      const auto back
          = geometry.reverse (op, input, geometry.forward (op, input, p));
      check (std::abs (back.x - p.x) < 1e-9 && std::abs (back.y - p.y) < 1e-9);
    }
  int seen = 0, inside = 0;
  for (int y = 0; y < input.height; ++y)
    for (int x = 0; x < input.width; ++x)
      {
        const auto p
            = geometry.forward (op, input, { double (x), double (y) });
        const int u = int (std::lround (p.x)), v = int (std::lround (p.y));
        if (!intersection (output, { u, v, 1, 1 }))
          continue;
        ++inside;
        check (picture (u, v) == label (x, y));
        check (required_input (op, input, { u, v, 1, 1 })
               == pixel_rect{ x, y, 1, 1 });
      }
  for (int y = output.y; y < output.y + output.height; ++y)
    for (int x = output.x; x < output.x + output.width; ++x)
      seen += picture (x, y) != 0;
  check (seen == inside && inside);
}
}
