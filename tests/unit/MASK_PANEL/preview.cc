/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/crop/settings.h"
#include "ops/exposure/settings.h"
#include "runtime/cache.h"
#include "runtime/frame_output.h"
#include "runtime/tiles.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/render.h"

#include <cmath>
#include <cstdio>
#include <source_location>

using namespace dt;

static void
_check (bool condition,
        std::source_location at = std::source_location::current ())
{
  if (!condition)
    {
      std::fprintf (stderr, "failed at %u\n", at.line ());
      std::abort ();
    }
}

int
main ()
{
  const pinned_source source (std::array<std::uint8_t, 1>{ 68 });
  const pixel_rect bounds{ 0, 0, 32, 16 };
  auto input = image_buffer::allocate (
      bounds, { color_model::rgb, channel_role::alpha });
  for (int y = 0; y < 16; ++y)
    for (int x = 0; x < 32; ++x)
      for (int c = 0; c < 4; ++c)
        input (x, y, c) = c == 3 ? .3f : x / 64.f;
  const auto original = cases::rgb_original (source.id (), input);
  revision_resources assets;
  assets.originals.emplace (source.id (), source);
  constexpr instance_id first{ 1 }, second{ 2 };
  constexpr mask_id mask{ 77 };
  edit image{};
  image.source = source.id ();
  image.working = original.facts.working;
  image.stack = { { first, exposure_settings{ 1 }, false, mask },
                  { second, crop_settings{ .25f, 0, .75f, 1 } } };
  image.masks.emplace (mask, dt::mask{ first, .25f });
  auto root = cases::valid (image);
  render_options options{ photo_bounds (image, original) };
  options.plane = mask;
  options.purpose = render_purpose::export_file;
  const auto request = [&] { return capture_request (root, assets, options); };
  const auto file = evaluate_photo (request (), original);
  _check (file.plane.has_value () && !file.channel);
  options.show_mask = true;
  try
    {
      request ();
      return 1;
    }
  catch (const std::invalid_argument &)
    {
    }
  options.purpose = render_purpose::preview;
  options.display = display_targets{ bind_target (image.output) };
  const auto display = request ();
  const memory_budget budget (32 * 1024 * 1024);
  const auto shown = evaluate_tiled (display, original, budget, { 5, 6 });
  const auto before = make_frame (*display, shown);
  _check (before.mask_displayed);
  const auto codes = encode_frame (before);
  auto empty = image;
  empty.stack.front ().enabled = true;
  empty.stack.front ().opacity = .5f;
  empty.masks.at (mask).value = mask_group{};
  const auto fallback
      = capture_request (cases::valid (empty), assets, options);
  const auto flat = evaluate_photo (fallback, original);
  const auto plain = make_frame (*fallback, flat);
  _check (!flat.plane && !plain.mask_displayed);
  const auto no_tint = encode_frame (plain);
  const auto sample = options.region;
  _check (no_tint (sample.x, sample.y, 0) == no_tint (sample.x, sample.y, 2));
  const auto x = options.region.x, y = options.region.y;
  const auto close
      = [] (float a, float b) { return std::abs (a - b) < .00002f; };
  const auto gamma
      = [] (float v) { return 1.055f * std::pow (v, 1.f / 2.4f) - .055f; };
  _check (close (codes (x, y, 2),
                 .75f * gamma (.7f * gamma (.125f) + .3f * .25f)));
  for (int i = 0; i < 16; i++)
    {
      _check (close (codes (x + i, y, 0) - codes (x + i, y, 2),
                     file.plane.value () (x + i, y)));
      _check (codes (x + i, y, 3) == 1 && shown.pixels (x + i, y, 3) == .3f);
    }
  options.channel = channel_view{ first, guide::candidate, mask_channel::red };
  options.show_mask = false;
  const auto candidate = request ();
  const auto values = evaluate_tiled (candidate, original, budget, { 5, 6 });
  const auto frame = make_frame (*candidate, values);
  _check (frame.channel.has_value ()
          && frame.channel.value () (x + 4, y) == .375f);
  const auto red = encode_frame (frame);
  _check (close (red (x, y, 0), gamma (.25f)) && red (x, y, 1) == 0);
  const auto limits
      = pick_band (*frame.channel, mask_channel::red, { x + 1, y, 3, 1 })
            .limits;
  _check (close (limits[0], .28125f - .01f)
          && close (limits[1], .28125f + .01f)
          && close (limits[2], .34375f - .01f)
          && close (limits[3], .34375f + .01f));
  const auto key = make_cache_key (*candidate, original);
  render_cache cache (budget);
  _check (cache.publish (key, values));
  options.channel->from = guide::input;
  const auto in = request ();
  _check (make_cache_key (*in, original) != key
          && cache.find (key)->channel.value () (x, y) == .25f);
  _check (evaluate_photo (in, original).channel.value () (x, y) == .125f);
  auto shifted = image_buffer::allocate (
      { 5, 7, 2, 1 }, { color_model::none, channel_role::coverage });
  shifted (5, 7) = .97f;
  shifted (6, 7) = .03f;
  const auto hue = pick_band (shifted, mask_channel::hz, shifted.bounds ());
  _check (hue.invert && close (hue.limits[0], .02f)
          && close (hue.limits[3], .98f));
  options.purpose = render_purpose::export_file;
  options.display.reset ();
  try
    {
      request ();
      return 2;
    }
  catch (const std::invalid_argument &)
    {
    }
}
