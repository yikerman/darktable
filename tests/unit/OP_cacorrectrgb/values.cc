/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/cacorrectrgb/settings.h"
#include "runtime/tiles.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/operations.h"

#include <cmath>
#include <source_location>

using namespace dt;
using namespace dt::ops;

static void
_require (bool pass,
          std::source_location site = std::source_location::current ())
{
  if (!pass)
    throw std::runtime_error (std::to_string (site.line ()));
}

static void
_close (float a, float b, float tolerance = 1e-6f,
        std::source_location site = std::source_location::current ())
{
  _require (std::abs (a - b) <= tolerance, site);
}

static image_buffer
_edge (pixel_rect area, double scale, int guide)
{
  auto pixels = image_buffer::allocate (
      area, { color_model::rgb, channel_role::alpha }, { scale });
  for (int y = 0; y < area.height; ++y)
    for (int x = 0; x < area.width; ++x)
      {
        const auto set
            = [&] (int c, float v) { pixels (area.x + x, area.y + y, c) = v; };
        const float dark = y < area.height / 2 ? .08f : .22f;
        const float light = y < area.height / 2 ? 1.3f : .74f;
        const int middle = area.width / 2;
        set (guide, x < middle ? dark : light);
        set ((guide + 1) % 3, x < middle + 3 ? dark : light);
        set ((guide + 2) % 3, x < middle - 3 ? dark : light);
        set (3, float (x + y) / float (area.width + area.height));
      }
  return pixels;
}

int
main (int argc, char **argv)
{
  const auto device = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  const memory_budget budget (8 * 1024 * 1024);
  cacorrectrgb_settings p;
  const auto run = [&] (const image_buffer &in)
    {
      const auto result = cases::apply (p, in, device, budget);
      _require (result.stats.target == device && result.stats.submitted == 1);
      _require (result.pixels.bounds () == in.bounds ()
                && result.pixels.grid () == in.grid ());
      return result.pixels;
    };

  constexpr pixel_rect area{ -13, 9, 93, 45 };
  p.strength = 3;
  for (auto guide : { cacorrectrgb_guide::red, cacorrectrgb_guide::green,
                      cacorrectrgb_guide::blue })
    {
      p.guide_channel = guide;
      const int g = int (guide), trailing = (g + 1) % 3, leading = (g + 2) % 3;
      for (const double scale : { .5, 1. })
        {
          const auto input = _edge (area, scale, g);
          const int x = area.x + area.width / 2, y = area.y + 10;
          for (bool refine : { false, true })
            {
              p.refine_manifolds = refine;
              for (auto mode :
                   { cacorrectrgb_mode::standard, cacorrectrgb_mode::darken,
                     cacorrectrgb_mode::brighten })
                {
                  p.mode = mode;
                  const auto output = run (input);
                  for (int row = area.y; row < area.y + area.height; ++row)
                    for (int col = area.x; col < area.x + area.width; ++col)
                      {
                        _close (output (col, row, g), input (col, row, g), 0);
                        _close (output (col, row, 3), input (col, row, 3), 0);
                        for (int c : { trailing, leading })
                          {
                            const float before = input (col, row, c);
                            const float after = output (col, row, c);
                            _require (std::isfinite (after) && after >= 0);
                            if (mode == cacorrectrgb_mode::darken)
                              _require (after <= before + 1e-6f);
                            if (mode == cacorrectrgb_mode::brighten)
                              _require (after >= before - 1e-6f);
                          }
                      }
                  if (mode != cacorrectrgb_mode::brighten)
                    _require (output (x - 1, y, leading)
                              < input (x - 1, y, leading) - .2f);
                  if (mode != cacorrectrgb_mode::darken)
                    _require (output (x + 1, y, trailing)
                              > input (x + 1, y, trailing) + .2f);
                }
            }
        }
    }

  // constant colors yield the same local channel ratio at every point
  p = {};
  p.radius = 500;
  for (bool refine : { false, true })
    {
      p.refine_manifolds = refine;
      for (const auto box :
           { pixel_rect{ 12, -1, 1, 1 }, pixel_rect{ -8, 2, 29, 1 },
             pixel_rect{ 4, 4, 1, 29 } })
        {
          auto flat = image_buffer::allocate (
              box, { color_model::rgb, channel_role::alpha });
          const std::array color{ 2e-6f, 3e-6f, 4e-6f, .37f };
          for (int y = box.y; y < box.y + box.height; ++y)
            for (int x = box.x; x < box.x + box.width; ++x)
              for (int c = 0; c < 4; ++c)
                flat (x, y, c) = color[c];
          auto same = run (flat);
          for (int y = box.y; y < box.y + box.height; ++y)
            for (int x = box.x; x < box.x + box.width; ++x)
              for (int c = 0; c < 4; ++c)
                _close (same (x, y, c), color[c], 1e-10f);
        }
    }

  p.radius = 5;
  p.mode = cacorrectrgb_mode::standard;
  const auto original = _edge (area, 1., int (p.guide_channel));
  const auto magnified = _edge (area, 2., int (p.guide_channel));
  const auto native = run (original);
  const auto zoom = run (magnified);
  constexpr pixel_rect window{ -3, 16, 15, 23 };
  _require (cases::needs (p, area, window) == area);
  for (int y = window.y; y < window.y + window.height; ++y)
    for (int x = window.x; x < window.x + window.width; ++x)
      for (int c = 0; c < 4; ++c)
        _close (native (x, y, c), zoom (x, y, c), 0);

  try
    {
      cases::apply (p, original.crop (window), device, budget, area);
      return 1;
    }
  catch (const std::invalid_argument &)
    {
    }

  const pinned_source source (std::array<std::uint8_t, 1>{ 3 });
  edit image{};
  image.source = source.id ();
  image.stack = { { instance_id{ 1 }, p, true, {} } };
  revision_resources available;
  available.originals.emplace (source.id (), source);
  input_facts facts{};
  facts.decoder = image_decoder::tiff;
  facts.full = facts.active = area;
  facts.working = image.working;
  const decoded_image decoded{ source.id (), facts, original };
  _require (*decode_edit (encode_edit (cases::valid (image))) == image);
  const auto request
      = capture_request (cases::valid (image), available, { area });
  const auto whole = evaluate_photo (request, decoded);
  tile_stats stats;
  const auto tiled = evaluate_tiled (request, decoded, budget,
                                     { 31, 23, false, &stats, device });
  _require (stats.whole_frame);
  for (int y = area.y; y < area.y + area.height; ++y)
    for (int x = area.x; x < area.x + area.width; ++x)
      for (int c = 0; c < 4; ++c)
        _close (tiled.pixels (x, y, c), whole.pixels (x, y, c),
                device == backend::cpu ? 0.f : .0004f);

  const auto scratch = cases::scratch (p, area.width * area.height, area);
  try
    {
      cases::apply (p, original, device, memory_budget (scratch - 1));
      return 2;
    }
  catch (const std::bad_alloc &)
    {
    }
}
