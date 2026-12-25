/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "dt_hl_permutohedral_project_cpu.h"
#include "ir/edit_codec.h"
#include "runtime/operation.h"
#include "runtime/support.h"
#include "runtime/tiles.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <source_location>

using namespace dt;

static void
_expect (float value, double reference,
         std::source_location at = std::source_location::current ())
{
  if (!(std::abs (value - reference) < 2e-5))
    {
      std::fprintf (stderr, "line %u got %.9g expected %.9g\n", at.line (),
                    value, reference);
      std::abort ();
    }
}

static image_buffer
_edge (pixel_rect frame, sample_grid grid = {})
{
  auto input = image_buffer::allocate (
      frame, { color_model::rgb, channel_role::alpha }, grid);
  for (int y = 0; y < frame.height; ++y)
    for (int x = 0; x < frame.width; ++x)
      {
        const int i = frame.x + x, j = frame.y + y;
        input (i, j, 0) = (x == 40 && y == 33) ? 1.25f : .25f;
        input (i, j, 1) = x < 41 ? .125f : .375f;
        input (i, j, 2) = ((x + 2 * y) % 5 - 2) / 64.f - .125f;
        input (i, j, 3) = ((x + 3 * y) % 9) / 8.f;
      }
  return input;
}

static void
_weights ()
{
  using Halide::Runtime::Buffer;
  auto input = Buffer<float>::make_interleaved (19, 1, 4);
  Buffer<float> weights (6, 19, 1);
  Buffer<int> keys (6, 19, 1);
  const auto project = [&]
    {
      return dt_hl_permutohedral_project_cpu (input, .5f, 10000, 10000, 10000,
                                              keys, weights);
    };
  for (float level : { 1600.f, -4000.f, 4000.f })
    {
      input.fill (level);
      if (project ())
        throw std::runtime_error ("bilateral projection failed");
      for (int x = 0; x < 19; ++x)
        {
          double total = 0;
          for (int k = 0; k < 6; ++k)
            {
              const auto weight = weights (k, x, 0);
              if (!(weight >= -1e-6f && weight <= 1.000001f))
                throw std::runtime_error ("invalid simplex weights");
              total += weight;
            }
          _expect (total, 1);
        }
    }
  input (0, 0, 0) = 1e6f;
  if (project () != halide_error_code_requirement_failed)
    throw std::runtime_error ("unrepresentable lattice key");
}

int
main (int argc, char **argv)
{
  const auto target = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  const memory_budget budget (32 << 20);
  if (target == backend::cpu)
    _weights ();
  auto p = defaults ("bilateral");
  auto &radius = std::get<float> (p.fields.at ("radius"));
  auto &red = std::get<float> (p.fields.at ("red"));
  auto &green = std::get<float> (p.fields.at ("green"));
  auto &blue = std::get<float> (p.fields.at ("blue"));
  if (radius != 15.f || red != .005f || green != .005f || blue != .005f)
    return 1;
  const auto apply = [&] (const image_buffer &input, std::size_t calls)
    {
      const operation_context context{ p, input.bounds (),
                                       DT_COLORSPACE_LIN_REC709 };
      auto result = run_operation (input, context, target, budget);
      if (result.stats.target != target || result.stats.submitted != calls
          || result.pixels.grid () != input.grid ()
          || result.pixels.bounds () != input.bounds ()
          || result.pixels.format () != input.format ())
        throw std::runtime_error ("unexpected bilateral dispatch");
      const auto r = input.bounds ();
      for (int y = r.y; y < r.y + r.height; ++y)
        for (int x = r.x; x < r.x + r.width; ++x)
          if (result.pixels (x, y, 3) != input (x, y, 3))
            throw std::runtime_error ("bilateral changed alpha");
      return result.pixels;
    };

  const pixel_rect frame{ 7, -5, 83, 67 };
  const operation_grid full{ 83, 67 };
  auto rgb = _edge (frame);
  if (support_for (p, full).radius || apply (rgb, 1) (47, 28) != 1.25f)
    return 2;
  radius = 2;
  if (support_for (p, { 83, 67, .04 }).radius
      || apply (_edge (frame, { .04 }), 1) (47, 28) != 1.25f)
    return 3;
  if (support_for (p, { 83, 67, .5 }).radius != 4
      || support_for (p, { 83, 67, 1 }).radius != 8
      || support_for (p, { 83, 18 }).radius != 4
      || support_for (p, { 83, 14 }).radius)
    return 4;

  // a single impulse beside a green step, with spatial sigma one. summing
  // the separable Gaussian on each side gives the exact center quotient
  {
    auto patch = _edge (frame, { .5 });
    for (int y = -5; y < 62; ++y)
      for (int x = 7; x < 90; ++x)
        patch (x, y, 2) = -.25f;
    patch (7, -5, 0) = -2.f;
    red = .5f;
    green = .0625f;
    const double half
        = std::exp (-.5) + std::exp (-2.) + std::exp (-4.5) + std::exp (-8.);
    const double sum = 1 + 2 * half;
    const double left = (sum * (1 + half) - 1) * std::exp (-2.);
    const double right = sum * half * std::exp (-2. - 8.);
    const auto result = apply (patch, 1);
    _expect (result (47, 28), .25 + 1. / (1 + left + right));
    _expect (result (47, 28, 1), .125 + .25 * right / (1 + left + right));
    _expect (result (47, 28, 2), -.25);
    if (result (7, -5) != -2.f || result (48, -2, 1) != .375f)
      return 5;
    std::swap (red, green);
    const auto channels = apply (patch, 1);
    _expect (channels (47, 28), 1.25);
    if (!(channels (48, 28, 1) < .35f))
      return 6;
  }

  // single-thread reference from 568e41788a src/iop/bilateral.cc:278
  radius = 2.25f;
  red = .5f;
  green = .0625f;
  blue = .125f;
  {
    const auto result = apply (rgb, 9);
    _expect (result (7, -5, 2), -.127385303);
    _expect (result (46, 28), .252285063);
    _expect (result (47, 28), .506434858);
    _expect (result (47, 28, 1), .125);
    _expect (result (48, 28, 1), .375);
    _expect (result (89, 61, 2), -.120905884);
    std::swap (red, green);
    const auto channels = apply (rgb, 9);
    _expect (channels (47, 28), 1.25);
    _expect (channels (46, 28, 1), .189439699);
    _expect (channels (48, 28, 1), .280701995);
    red = .5f;
    blue = .001f;
    const auto fine = apply (rgb, 9);
    _expect (fine (47, 28), .779409051);
    _expect (fine (47, 28, 2), -.140625);
  }

  pinned_source source (std::array<std::uint8_t, 1>{ 1 });
  revision_resources resources;
  resources.originals.emplace (source.id (), source);
  edit image{};
  image.source = source.id ();
  image.masks.emplace (mask_id{ 1 }, mask{ instance_id{ 2 }, .75f });
  input_facts facts{};
  facts.decoder = image_decoder::tiff;
  facts.full = facts.active = frame;
  facts.working = image.working;
  const decoded_image original{ source.id (), facts, rgb };
  blue = .125f;
  for (const float size : { 1.f, 2.25f })
    {
      radius = size;
      const int halo = size == 1 ? 4 : 9;
      if (required_input (p, frame, { 40, 30, 1, 1 })
          != pixel_rect{ 40 - halo, 30 - halo, 1 + 2 * halo, 1 + 2 * halo })
        return 7;
      image.stack = { { instance_id{ 1 }, exposure{ .25f } },
                      { instance_id{ 2 }, p, true, mask_id{ 1 } } };
      auto saved
          = std::make_shared<const edit> (decode_edit (encode_edit (image)));
      if (*saved != image)
        return 8;
      auto request = capture_request (saved, resources, { frame });
      const auto whole = evaluate_photo (request, original);
      tile_stats stats;
      const auto tiled = evaluate_tiled (request, original, budget,
                                         { 21, 19, false, &stats, target });
      if (stats.whole_frame || stats.tiles != 16
          || stats.max_input_pixels
                 > std::size_t (21 + 2 * halo) * (19 + 2 * halo)
          || (target != backend::cpu && stats.device_tiles != stats.tiles))
        return 9;
      render_options thumb{ frame };
      thumb.purpose = render_purpose::thumbnail;
      const auto edited = evaluate_photo (
          capture_request (saved, resources, thumb), original);
      for (int y = -5; y < 62; ++y)
        for (int x = 7; x < 90; ++x)
          for (int c = 0; c < 4; ++c)
            {
              _expect (tiled.pixels (x, y, c), whole.pixels (x, y, c));
              _expect (edited.pixels (x, y, c), whole.pixels (x, y, c));
            }
    }
  if (budget.used () || !operation_scratch (p, 83 * 67, full))
    return 10;
  try
    {
      run_operation (rgb, { p, frame, image.working }, backend::cpu,
                     memory_budget (rgb.raw ()->size_in_bytes ()));
      return 11;
    }
  catch (const std::bad_alloc &)
    {
    }
  red = 0;
  try
    {
      apply (rgb, 9);
      return 12;
    }
  catch (const std::invalid_argument &)
    {
    }
}
