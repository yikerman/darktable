/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "kernels/blurs_convolve.h"
#include "kernels/histogram_rgb.h"
#include "runtime/operation.h"
#include "runtime/support.h"
#include "runtime/tiles.h"
#include "tests/unit/support/operations.h"

#include <cmath>
#include <set>

using namespace dt;

int
main (int argc, char **argv)
{
  const auto target = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  const pixel_rect bounds{ 7, 13, 17, 9 };
  const sample_format rgba{ color_model::rgb, channel_role::alpha };
  auto image = image_buffer::allocate (bounds, rgba);
  for (int y = 13; y < 22; ++y)
    for (int x = 7; x < 24; ++x)
      {
        image (x, y, 0) = x == 7 && y == 13 ? 1.f : 0.f;
        image (x, y, 1) = .4f;
        image (x, y, 2) = .5f;
        image (x, y, 3) = .75f;
      }
  image (8, 13, 0) = .3f;
  auto p = defaults ("velvia");
  if (cases::needs (p, bounds, { 9, 14, 2, 3 }, .5)
      != pixel_rect{ 9, 14, 2, 3 })
    return 20;
  const auto muted = preset ("velvia", { "muted", { { "strength", 5.f } } });
  if (muted.get ("strength") != 5 || muted.get ("bias") != p.get ("bias"))
    return 21;
  try
    {
      preset ("velvia", { "bad", { { "bias", 2.f } } });
      return 22;
    }
  catch (const std::logic_error &)
    {
    }
  for (const auto *op : operations ())
    {
      std::set<std::string_view> names;
      for (const auto &choice : op->presets)
        if (!*choice.label || !names.insert (choice.label).second
            || !valid_operation (preset (op->name, choice)))
          return 23;
    }
  const memory_budget pool (65536);
  const auto working = DT_COLORSPACE_LIN_REC709;
  const auto context = cases::context_of (p, image);
  for (const auto bad :
       { pixel_rect{ 7, 13, 0, 9 }, pixel_rect{ 8, 13, 17, 9 } })
    {
      try
        {
          run_operation (image, cases::context_of (p, image, bad), target,
                         pool);
          return 24;
        }
      catch (const std::invalid_argument &)
        {
        }
    }
  {
    const auto result = run_operation (image, context, target, pool);
    if (result.stats.target != target || result.stats.submitted != 1)
      return 1;
    if (!(std::abs (result.pixels (8, 13, 0) - .2765623f) < .000002f)
        || result.pixels (8, 13, 3) != .75f)
      return 2;
  }
  if (pool.used ())
    return 3;
  try
    {
      operation ("unregistered");
      return 4;
    }
  catch (const std::invalid_argument &)
    {
    }
  try
    {
      run_operation (image_buffer::allocate (
                         bounds, { color_model::lab, channel_role::alpha }),
                     context, target, pool);
      return 5;
    }
  catch (const std::invalid_argument &)
    {
    }

  pinned_source source (std::array<std::uint8_t, 1>{ 4 });
  edit authored{};
  authored.source = source.id ();
  authored.stack = { { instance_id{ 8 }, p, true, mask_id{ 2 } } };
  authored.masks.emplace (mask_id{ 2 }, mask{ instance_id{ 8 }, .5f });
  if (decode_edit (encode_edit (authored)) != authored)
    return 6;
  revision_resources available;
  available.originals.emplace (source.id (), source);
  const auto request = capture_request (
      std::make_shared<const edit> (authored), available, { bounds });
  auto plan = prepare_render (request);
  plan.device = target;
  const auto result = evaluate_cpu (plan, { source.id (), image });
  if (!(std::abs (result.pixels (8, 13, 0) - .28828115f) < .000002f))
    return 7;
  input_facts facts{};
  facts.decoder = image_decoder::tiff;
  facts.working = working;
  facts.full = facts.active = bounds;
  facts.exif_orientation = 1;
  const decoded_image original{ source.id (), facts, image };
  {
    const auto tiled = evaluate_tiled (request, original, pool, { 5, 3 });
    for (int y = 13; y < 22; ++y)
      for (int x = 7; x < 24; ++x)
        for (int c = 0; c < 4; ++c)
          if (!(std::abs (tiled.pixels (x, y, c) - result.pixels (x, y, c))
                < 1e-6f))
            return 8;
  }
  auto invalid = authored;
  std::get<operation_values> (invalid.stack[0].params).fields["bias"] = 3.f;
  try
    {
      encode_edit (invalid);
      return 9;
    }
  catch (const std::invalid_argument &)
    {
    }

  // the two horizontal taps repeat the left edge. the full-domain
  // histogram must see that corner once, independently of the tile size.
  const auto taps = std::make_shared<Halide::Runtime::Buffer<float>> (6);
  const float weights[]{ -1, 0, .5f, 0, 0, .5f };
  std::copy_n (weights, 6, taps->data ());
  auto blur = [&] (device_chain &chain)
    {
      auto out = chain.allocate (bounds, rgba);
      chain.submit (kernels::blurs_convolve, image, taps, out);
      return out;
    };
  auto reduce = [&] (device_chain &chain)
    {
      auto out = blur (chain);
      auto histogram = chain.array<std::uint32_t> ({ 4, 256 });
      chain.submit (kernels::histogram_rgb, out, histogram);
      return histogram;
    };
  {
    const auto reduced = run_device (target, pool, {}, reduce);
    if (reduced.stats.target != target || reduced.stats.submitted != 2
        || (*reduced.pixels) (0, 255) != 1 || (*reduced.pixels) (0, 0) != 150)
      return 10;
  }
  if (pool.used ())
    return 11;
  try
    {
      run_device (target, memory_budget (4096), {}, reduce);
      return 12;
    }
  catch (const std::bad_alloc &)
    {
    }
  std::stop_source stop;
  try
    {
      run_device (target, pool, stop.get_token (),
                  [&] (device_chain &chain)
                    {
                      auto out = reduce (chain);
                      stop.request_stop ();
                      return out;
                    });
      return 13;
    }
  catch (const job_canceled &)
    {
    }
  if (pool.used () || pool.peak () > pool.capacity ())
    return 14;
}
