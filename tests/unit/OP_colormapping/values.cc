/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/colormapping/settings.h"
#include "runtime/tiles.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/operations.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <source_location>

using namespace dt;
using namespace dt::ops;

static void
_near (float actual, double expected,
       std::source_location site = std::source_location::current ())
{
  if (!(std::abs (actual - expected) < .00005))
    {
      std::fprintf (stderr, "line %u got %.10g expected %.10g\n", site.line (),
                    actual, expected);
      std::abort ();
    }
}

static constexpr sample_format lab{ color_model::lab, channel_role::alpha };

static image_buffer
_photo (bool reference)
{
  auto samples = image_buffer::allocate ({ -4, 7, 8, 130 }, lab);
  for (int y = 7; y < 137; ++y)
    for (int x = -4; x < 4; ++x)
      {
        const float sign = x % 2 ? 1 : -1;
        const bool rare = x < -2;
        samples (x, y, 0) = (rare ? 25.f : 75.f) - (reference ? 0.f : 12.5f);
        samples (x, y, 1) = reference ? (rare ? 22 + 2 * sign : -20 + sign)
                                      : (rare ? -22 : 20) + sign;
        samples (x, y, 2) = reference ? (rare ? 34 + 4 * sign : -16 + 2 * sign)
                                      : (rare ? -34 : 16) + 2 * sign;
        samples (x, y, 3) = .25f;
      }
  return samples;
}

static void
_tiled (const colormapping_settings &p, backend device,
        const memory_budget &budget)
{
  constexpr pixel_rect frame{ -9, 13, 529, 91 };
  auto rgb = image_buffer::allocate (
      frame, { color_model::rgb, channel_role::alpha });
  for (int y = 13; y < 104; ++y)
    for (int x = -9; x < 520; ++x)
      {
        rgb (x, y, 0) = x < 205 ? .1f : .32f;
        rgb (x, y, 1) = x + y > 315 ? .05f : .82f;
        rgb (x, y, 2) = y < 40 ? .37f : .015f;
        rgb (x, y, 3) = .625f;
      }
  const pinned_source source (std::array<std::uint8_t, 1>{ 1 });
  edit image{};
  image.source = source.id ();
  image.stack = { { instance_id{ 1 }, p } };
  const auto restored = decode_edit (encode_edit (cases::valid (image)));
  if (*restored != image)
    std::abort ();
  revision_resources available;
  available.originals.emplace (source.id (), source);
  input_facts facts{};
  facts.decoder = image_decoder::tiff;
  facts.full = facts.active = frame;
  facts.working = image.working;
  const decoded_image original{ source.id (), facts, rgb };
  const auto request = capture_request (restored, available, { frame });
  const auto whole = evaluate_photo (request, original);
  tile_stats stats;
  const auto tiled = evaluate_tiled (request, original, budget,
                                     { 83, 91, false, &stats, device });
  if (stats.whole_frame || stats.tiles != 7
      || stats.max_input_pixels >= 529 * 91
      || (device != backend::cpu && stats.device_tiles != stats.tiles))
    std::abort ();
  for (int y = 13; y < 104; ++y)
    for (int x = -9; x < 520; ++x)
      for (int c = 0; c < 4; ++c)
        _near (tiled.pixels (x, y, c), whole.pixels (x, y, c));
}

int
main (int argc, char **argv)
{
  const auto device = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  const memory_budget budget (32 * 1024 * 1024);
  const auto &spec = operation ("colormapping");
  const auto initial = defaults (spec.name).as<colormapping_settings> ();
  if (spec.instances != instance_policy::single || spec.order != 38
      || spec.model != color_model::lab || initial.n != 3
      || initial.dominance != 100 || initial.equalization != 50
      || initial.active ())
    return 1;

  auto target = _photo (false);
  colormapping_settings p{ .n = 2,
                           .source = acquire_palette (_photo (true), 2) };
  if (p.source.clusters
          != std::vector<mapping_cluster>{ { 22, 34, 2, 4, .25f },
                                           { -20, -16, 1, 2, .75f } }
      || p.source.cdf[511] != 0 || p.source.cdf[512] != 512
      || p.source.cdf[1535] != 512 || p.source.cdf[1536] != 2047
      || p.source != acquire_palette (_photo (true), 2))
    return 2;
  const auto apply = [&]
    {
      const auto result = cases::apply (p, target, device, budget);
      if (result.stats.target != device || result.stats.submitted != 1)
        std::abort ();
      return result.pixels;
    };
  auto partial = apply ();
  for (int c = 0; c < 4; ++c)
    _near (partial (-4, 7, c), target (-4, 7, c));
  p.target = acquire_palette (target, p.n);
  if (p.target.clusters
      != std::vector<mapping_cluster>{ { -22, -34, 1, 2, .25f },
                                       { 20, 16, 1, 2, .75f } })
    return 3;
  // both quantiles shift by 12.5, leaving no gradient for the bilateral filter
  for (float amount : { 0.f, .1f, 50.f, 100.f })
    {
      p.equalization = amount;
      const auto out = apply ();
      _near (out (-4, 7, 0), 12.5 + amount / 8);
      _near (out (0, 7, 0), 62.5 + amount / 8);
      _near (out (2, 7, 3), .25);
    }
  if (cases::reach (p, 1000, 1000, .5) != 100)
    return 4;
  _tiled (p, device, budget);
  p.equalization = 0;
  if (cases::reach (p, 1000, 1000) != 0)
    return 5;
  target (-4, 7, 1) = -22;
  target (-4, 7, 2) = -34;
  target (-3, 7, 0) = -7;
  target (-2, 7, 0) = 112;
  auto output = apply ();
  _near (output (-4, 7, 1), 22);
  _near (output (-4, 7, 2), 34);
  for (int c = 0; c < 3; ++c)
    _near (output (-3, 7, c), 0);
  _near (output (-2, 7, 0), 100);
  // squared distances from (-23,-32) to the two means are 5 and 43^2 + 48^2
  target (-4, 7, 1) = -23;
  target (-4, 7, 2) = -32;
  output = apply ();
  constexpr double far = 43 * 43 + 48 * 48;
  _near (output (-4, 7, 1), (far * 20 + 5 * (-63)) / (far + 5));
  _near (output (-4, 7, 2), (far * 38 + 5 * (-64)) / (far + 5));
  target (-4, 7, 1) = -22;
  target (-4, 7, 2) = -34;
  p.dominance = 0;
  output = apply ();
  _near (output (-4, 7, 1), -20);
  _near (output (-4, 7, 2), -16);
  const auto flat = acquire_palette (target.crop ({ -4, 7, 1, 1 }), 5);
  if (flat.clusters != std::vector<mapping_cluster> (5)
      || flat.cdf[256] != 2047)
    return 6;
  auto single = acquire_palette (_photo (true), 1);
  _near (single.clusters.front ().a, -9.5);
  _near (single.clusters.front ().b, -3.5);
  _near (single.clusters.front ().sigma_a,
         std::sqrt (.25 * 4 + .75 + .25 * .75 * 42 * 42));
  _near (single.clusters.front ().sigma_b,
         std::sqrt (.25 * 16 + .75 * 4 + .25 * .75 * 50 * 50));
  try
    {
      acquire_palette (target, 0);
      return 7;
    }
  catch (const std::invalid_argument &)
    {
    }
  std::stop_source canceled;
  canceled.request_stop ();
  try
    {
      acquire_palette (target, 2, canceled.get_token ());
      return 8;
    }
  catch (const job_canceled &)
    {
    }
  auto bad = operation_values (p);
  for (int n : { 0, 1, 3, 6 })
    {
      bad.fields.at ("n") = n;
      if (valid_operation (bad))
        return 9;
    }
  for (auto [index, value] : { std::pair{ 0, -1.f },
                               { 1, 1.f },
                               { 512, .5f },
                               { 2047, 2048.f },
                               { 2050, -1.f },
                               { 2052, 2.f },
                               { 2052, .5f },
                               { 2050, 0.f } })
    {
      bad = p;
      std::get<std::vector<float>> (bad.fields.at ("source")).at (index)
          = value;
      if (valid_operation (bad))
        return 10;
    }
}
