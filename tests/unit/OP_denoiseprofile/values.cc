/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/denoiseprofile/process.h"
#include "ops/exposure/settings.h"
#include "ops/rawprepare/settings.h"
#include "runtime/cache.h"
#include "tests/unit/COLOR_BOUNDARY/check.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/operations.h"

#include <algorithm>
#include <cmath>
#include <numeric>

using namespace dt;
using namespace dt::ops;
using cases::check;
using cases::close;
using s = denoiseprofile_settings;

namespace
{
void
_profiles ()
{
  input_facts facts{};
  facts.make = "Canon";
  facts.model = "EOS-1Ds";
  facts.iso = 100;
  const auto list = noise_profiles (facts);
  check (list.size () == 13
         && std::ranges::is_sorted (list, {}, &noise_measurement::iso));
  const auto selected = select_noise (facts, true);
  check (selected.source == noise_source::measured && selected.iso == 100);
  close (selected.noise.a[1], 2.55636558826934e-06, 1.e-12);
  close (selected.noise.b[0], 3.42833181794392e-08, 1.e-14);
  facts.iso = 150;
  facts.highlight_bias = 1.8f;
  const auto between = select_noise (facts, true);
  check (between.source == noise_source::interpolated && between.iso == 75
         && between.shift == 1);
  close (between.noise.a[1], (2.15965916027681e-06 + 2.55636558826934e-06) / 2,
         1.e-12);
  const auto initial = denoiseprofile_defaults (facts);
  check (initial.compensate_hilite_pres && !initial.profile
         && initial.radius == 1);
  close (initial.scattering, 3000 * between.noise.a[1], 1.e-8);
  facts.iso = 640;
  check (resolve_denoise (initial, facts).profile != between.noise);
  facts.dng_noise
      = noise_profile{ { .001f, .002f, .004f }, { .0001f, .0002f, .0003f } };
  check (select_noise (facts, false).source == noise_source::measured);
  facts.iso = 6400;
  check (select_noise (facts, false).source == noise_source::embedded);
  check (resolve_denoise (initial, facts).profile == facts.dng_noise);
  facts.model = "other";
  facts.dng_noise.reset ();
  check (select_noise (facts, true).source == noise_source::generic);
  s p{ .profile = selected.noise,
       .mode = denoise_mode::nlmeans_auto,
       .overshooting = 4 };
  const auto manual = resolve_denoise (p, facts);
  check (manual.profile == selected.noise);
  close (manual.scattering, 12000 * selected.noise.a[1], 1.e-8);
  close (manual.shadows, .1 - .1 * std::log (4. * selected.noise.a[1]), 2.e-7);
  auto invalid = operation_values (p);
  invalid.fields.at ("profile") = std::vector<float>{ 1, 0, 0, 0, 0, 0 };
  check (!valid_operation (invalid));
  invalid.fields.at ("profile") = std::vector<float>{ 1, 2, 3 };
  check (!valid_operation (invalid));
  p.bands[2][3] = 3;
  check (!valid_operation (p));
  const auto &spec = operation (s::name);
  check (spec.order == 9 && spec.presets.size () == 1);
  const auto preset_value = preset (s::name, spec.presets.front ()).as<s> ();
  check (preset_value.bands[4] == denoise_bands{}
         && preset_value.strength == 1.2f && preset_value.shadows == 0
         && !preset_value.profile);
}

void
_moved ()
{
  const pinned_source source (std::array<std::uint8_t, 1>{ 1 });
  revision_resources available;
  available.originals.emplace (source.id (), source);
  constexpr pixel_rect bounds{ 0, 0, 32, 32 };
  input_facts facts{};
  facts.decoder = image_decoder::bayer;
  facts.full = facts.active = bounds;
  auto input = image_buffer::allocate (
      bounds, { color_model::none, channel_role::sensor });
  const decoded_image image{ source.id (), facts, input };
  auto edited = *initial_edit (image);
  const sensor_levels wb{ 2, 1, 3, 1 };
  edited.stack.front ().params = rawprepare_settings{ .reference_gains = wb };
  edited.stack.push_back ({ { 91 }, exposure_settings{ .ev = 1 } });
  edited.stack.push_back ({ { 92 }, s{} });
  auto request
      = capture_request (cases::valid (edited), available, { bounds });
  const auto plan = prepare_render (request, [&] (const edit &)
                                      { return original_frame (image); });
  const auto &stage = plan.stages.back ();
  const auto context = context_of (plan, stage, stage.steps.back (), bounds);
  check (context.sensor_gains == wb);
  close (context.saturation[1]
             / stage.steps[stage.steps.size () - 2].saturation[1],
         2, 1.e-6);
}

void
_cache (const image_buffer &input)
{
  pinned_source source (std::array<std::uint8_t, 1>{ 1 });
  edit image{};
  image.source = source.id ();
  revision_resources available;
  available.originals.emplace (source.id (), source);
  input_facts facts{};
  facts.decoder = image_decoder::tiff;
  facts.full = facts.active = input.bounds ();
  facts.working = image.working;
  const decoded_image original{ source.id (), facts, input };
  for (auto mode : { denoise_mode::nlmeans, denoise_mode::nlmeans_auto,
                     denoise_mode::wavelets, denoise_mode::wavelets_auto,
                     denoise_mode::variance })
    {
      s p{ .profile = noise_profile{}, .mode = mode, .strength = 1.5f };
      p.bands[2][3] = .8f;
      image.stack = { { { 1 }, p } };
      const auto decoded = decode_edit (encode_edit (cases::valid (image)));
      check (*decoded == image);
      const auto request = [&] (render_purpose purpose)
        {
          return capture_request (
              decoded, available,
              { .region = input.bounds (), .purpose = purpose });
        };
      const auto full = request (render_purpose::export_file);
      const auto export_key = make_cache_key (*full, original);
      const bool search = mode == denoise_mode::nlmeans
                          || mode == denoise_mode::nlmeans_auto;
      for (auto purpose :
           { render_purpose::preview, render_purpose::thumbnail })
        {
          const auto reduced = request (purpose);
          const auto key = make_cache_key (*reduced, original);
          check ((key != export_key) == search);
          if (!search)
            continue;
          render_cache cache (memory_budget (8 * 1024 * 1024));
          check (cache.publish (key, evaluate_photo (reduced, original)));
          check (!cache.find (export_key));
          cache.clear ();
          check (cache.publish (export_key, evaluate_photo (full, original)));
          check (!cache.find (key));
        }
    }
}
}

int
main (int argc, char **argv)
{
  _profiles ();
  _moved ();
  const auto device = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  const memory_budget budget (32 * 1024 * 1024);
  constexpr pixel_rect frame{ 0, 0, 20, 20 };
  auto image = image_buffer::allocate (
      frame, { color_model::rgb, channel_role::alpha });
  auto context = cases::context_of (image);
  context.sensor_gains = { 2, 1, 3, 1 };
  const auto apply = [&] (const s &p)
    {
      auto result = run_operation (image, present (bind_operation (p)),
                                   context, device, budget);
      check (result.stats.target == device);
      return result.pixels;
    };
  for (int y = 0; y < 20; ++y)
    for (int x = 0; x < 20; ++x)
      {
        for (int c = 0; c < 3; ++c)
          image (x, y, c) = .001f * (x + 1) + .0001f * c;
        image (x, y, 3) = .02f * y;
      }
  _cache (image);
  s p{ .mode = denoise_mode::nlmeans,
       .radius = 0,
       .nbhood = 1,
       .scattering = 0,
       .shadows = 0,
       .bias = 0 };
  // a one-column window reflects every horizontal offset onto its center
  const auto strip = image.crop ({ 5, 7, 1, 9 });
  const auto narrow = cases::apply (p, strip, device, budget);
  check (narrow.stats.target == device);
  for (int y = 7; y < 16; ++y)
    {
      close (narrow.pixels (5, y, 0), image (5, y, 0), 1.e-7);
      check (narrow.pixels (5, y, 3) == image (5, y, 3));
    }

  // unit patch weights, two reflected neighbors and the center
  auto out = apply (p);
  close (out (0, 11, 0), .005 / 3, 1.e-7);
  close (out (19, 7, 1), .0201 - .002 / 3, 1.e-7);
  check (out (19, 7, 3) == image (19, 7, 3));
  p.mode = denoise_mode::variance;
  const auto measured = run_device (
      device, budget, {},
      [&] (device_chain &chain)
        {
          const auto v = denoiseprofile_variance (chain, image, p, context);
          for (int c = 0; c < 3; ++c)
            {
              // population variance of twenty consecutive integers, repeated
              // twenty times
              const double variance = (400. - 1) / 12 * 1.e-6 * 400 / 399;
              const double gain = context.sensor_gains[c];
              close (v[c], variance / (.05 * 1.e-4 * gain * gain), .0001);
            }
          return apply_operation (chain, image, present (bind_operation (p)),
                                  context);
        });
  check (measured.stats.target == device
         && measured.pixels (10, 3, 1) == image (10, 3, 1));
  for (int y = 0; y < 20; ++y)
    for (int x = 0; x < 20; ++x)
      image (x, y, 0) = x == 10 && y == 10 ? .001f : 0;
  p.mode = denoise_mode::wavelets;
  p.wavelet_color_mode = denoise_color::rgb;
  auto blurred = apply (p);
  // one five-tap scale, detail below threshold and distance weight one
  close (blurred (10, 10, 0), .001 * 36 / 256, 1.e-7);
  close (blurred (11, 10, 0), .001 * 24 / 256, 1.e-7);
  p.bands[1].fill (0);
  close (apply (p) (10, 10, 0), .001, 1.e-7);
  for (int y = 0; y < 20; ++y)
    for (int x = 0; x < 20; ++x)
      image (x, y, 0) = .003f * (x + 1) + .0004f * ((x * y) % 5);
  const noise_profile low{ { .00001f, .00001f, .00001f }, {} },
      high{ { .001f, .001f, .001f }, {} };
  for (auto mode : { denoise_mode::nlmeans, denoise_mode::nlmeans_auto,
                     denoise_mode::wavelets, denoise_mode::wavelets_auto })
    {
      s test{ .profile = low, .mode = mode };
      const auto a = apply (test);
      test.profile = high;
      const auto b = apply (test);
      check (std::abs (a (10, 10, 0) - b (10, 10, 0)) > 1.e-6f);
      test.wb_adaptive_anscombe = false;
      const auto c = apply (test);
      // the red gain already equals the mean, only green and blue must change
      check (std::abs (c (10, 10, 1) - b (10, 10, 1)) > 1.e-6f);
      check (a (0, 5, 3) == image (0, 5, 3));
    }
  float below = std::exp (-2.f);
  while (1.8f + .1f * std::log (1 / below) >= 2)
    below = std::nextafter (below, 1.f);
  for (float g : { .14f, below, std::exp (-2.f), .1f })
    {
      context.sensor_gains[0] = g;
      s test{ .mode = denoise_mode::nlmeans,
              .radius = 0,
              .nbhood = 1,
              .scattering = 0,
              .shadows = 1.8f,
              .bias = 0 };
      const auto result = apply (test);
      check (std::isfinite (result (4, 4, 0)));
    }
}
