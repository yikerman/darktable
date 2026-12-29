/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/cacorrect/settings.h"
#include "ops/demosaic/settings.h"
#include "ops/highlights/settings.h"
#include "tests/unit/OP_crop/labels.h"
#include "tests/unit/support/render.h"

using namespace dt;
using namespace dt::ops;
using cases::check;

int
main (int argc, char **argv)
{
  const auto device = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  const pinned_source source (std::array<std::uint8_t, 1>{ 17 });
  constexpr pixel_rect bounds{ 0, 0, 720, 688 };
  input_facts facts{ .decoder = image_decoder::bayer,
                     .full = bounds,
                     .active = bounds,
                     .cfa = { { 0, 1, 1, 2 } },
                     .white = 1 };
  auto raw = image_buffer::allocate (
      bounds, { color_model::none, channel_role::sensor });
  // red and blue have opposite radial displacements, green has none
  for (int y = 0; y < bounds.height; ++y)
    for (int x = 0; x < bounds.width; ++x)
      {
        const int shift = 1 - (x % 2 + y % 2);
        const double u = x + .8 * shift * (x - 360) / 360;
        const double v = y + .75 * shift * (y - 344) / 344;
        raw (x, y)
            = float (.5 + .2 * std::sin (.37 * u) + .2 * std::cos (.33 * v));
      }
  const decoded_image original{ source.id (), facts, raw };
  revision_resources resources;
  resources.originals.emplace (source.id (), source);
  const cacorrect_settings ca{ cacorrect_settings::passes::twice, true };
  edit image{};
  image.source = source.id ();
  image.input = facts.traits ();
  image.stack
      = { { { 1 }, rawprepare_settings{ cases::unbalanced } },
          { { 2 },
            highlights_settings{ .mode = highlight_method::clip, .clip = .5f },
            false },
          { { 3 }, ca },
          { { 4 }, demosaic_settings{ reconstruction::rcd } } };
  const auto request = [&]
    { return capture_request (cases::valid (image), resources, { bounds }); };
  const auto render = [&] (bool enabled)
    {
      image.stack[2].enabled = enabled;
      tile_stats stats;
      auto result
          = evaluate_tiled (request (), original, memory_budget (512u << 20),
                            { 256, 192, false, &stats, device });
      check (!stats.retry_code
             && (device == backend::cpu || stats.device_tiles));
      return result.pixels;
    };
  const auto prefix = [&]
    {
      render_options options{ bounds };
      options.through = image.stack[2].id;
      return make_cache_key (
          *capture_request (cases::valid (image), resources, options),
          original);
    };
  const auto corrected = render (true);
  const auto color_key = prefix ();
  check (!cases::same (corrected, render (false), 1e-4f));
  image.stack.back ().params = demosaic_settings{ reconstruction::photosites };
  const auto debug = render (false);
  check (!cases::same (debug, render (true), 1e-4f));
  image.stack.back ().params = demosaic_settings{ reconstruction::monochrome };
  const auto plain = render (false);
  check (cases::same (plain, render (true), 0));
  check (prefix () != color_key);
  const auto stage = cases::plan (request (), original);
  const auto &step = stage.stages.back ().steps.at (2);
  check (step.frame.monochrome && !step.needs_everything ()
         && step.op.scratch (bounds.width * bounds.height, step.frame) == 0);
  const auto saved = decode_edit (encode_edit (cases::valid (image)));
  check (saved->stack[2].enabled
         && saved->stack[2].params.as<cacorrect_settings> () == ca);
  image.stack[1].enabled = true;
  const auto clipped = render (true);
  check (!cases::same (clipped, plain, 1e-4f));
  check (cases::same (clipped, render (false), 0));
  image = *saved;
  image.stack.back ().params = demosaic_settings{ reconstruction::rcd };
  check (cases::same (corrected, render (true), 0));
}
