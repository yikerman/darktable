/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/exposure/settings.h"
#include "runtime/dispatch.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/render.h"

#include <cmath>
#include <cstdio>
#include <source_location>

using namespace dt;

static void
_check (bool condition,
        std::source_location site = std::source_location::current ())
{
  if (!condition)
    {
      std::fprintf (stderr, "failed at line %u\n", site.line ());
      std::abort ();
    }
}

int
main ()
{
  const pinned_source source (std::array<std::uint8_t, 1>{ 61 });
  const pixel_rect bounds{ 0, 0, 13, 7 };
  auto input = image_buffer::allocate (
      bounds, { color_model::rgb, channel_role::alpha });
  for (int y = 0; y < bounds.height; ++y)
    for (int x = 0; x < bounds.width; ++x)
      for (int c = 0; c < 4; ++c)
        input (x, y, c) = c == 3 ? .7f : .2f;
  const auto original = cases::rgb_original (source.id (), input);
  revision_resources resources;
  resources.originals.emplace (source.id (), source);
  constexpr instance_id first{ 1 }, second{ 2 };
  constexpr mask_id plane{ 7 };
  edit image{};
  image.source = source.id ();
  image.stack = { { first, exposure_settings{ 1 }, true, plane, .5f },
                  { second, exposure_settings{ 1 }, true, plane } };
  image.masks.emplace (plane, mask{ first, .25f });
  const auto root = cases::valid (image);
  render_options options{ bounds };
  options.display = display_targets{ bind_target (image.output) };
  const auto capture
      = [&] { return capture_request (root, resources, options); };
  const auto normal = capture ();
  options.suppress_mask = first;
  const auto compare = capture ();
  options.suppress_mask = second;
  const auto later = capture ();
  _check (compare->closure.root == root && later->closure.root == root);
  render_dispatch engine ({ .edge = 3 });
  const auto expect = [&] (request_ptr request, float expected, bool reused)
    {
      render_stats stats;
      const auto result = engine.render (request, original, {}, &stats);
      _check (stats.reused == reused);
      for (int y = 0; y < bounds.height; ++y)
        for (int x = 0; x < bounds.width; ++x)
          {
            _check (std::abs (result.pixels (x, y, 0) - expected) < 1e-5f);
            _check (result.pixels (x, y, 3) == .7f);
          }
    };
  // each stop doubles the input. the two instances share a quarter-strength
  // mask but only the first uses half opacity
  expect (normal, .2f * 1.125f * 1.25f, false);
  expect (compare, .2f * 1.5f * 1.25f, false);
  expect (later, .2f * 1.125f * 2.f, false);
  expect (normal, .2f * 1.125f * 1.25f, true);
  options.suppress_mask = first;
  options.through = first;
  const auto isolated = capture ();
  _check (isolated->closure.inputs.at (isolated->closure.order.back ())
              .masks.empty ());
  expect (isolated, .2f * 1.5f, false);
  auto reject = [&]
    {
      try
        {
          capture ();
          return false;
        }
      catch (const std::invalid_argument &)
        {
          return true;
        }
    };
  options.suppress_mask = second;
  _check (reject ());
  options.through.reset ();
  options.display->proof = bind_target (image.output);
  _check (reject ());
  options.display.reset ();
  options.purpose = render_purpose::export_file;
  _check (reject ());
  options.suppress_mask.reset ();
  const auto file = evaluate_photo (capture (), original);
  _check (std::abs (file.pixels (0, 0, 0) - .2f * 1.125f * 1.25f) < 1e-5f);
}
