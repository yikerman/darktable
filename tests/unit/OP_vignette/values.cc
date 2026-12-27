/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/vignette/settings.h"
#include "runtime/tiles.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/operations.h"

#include <cmath>
#include <iostream>
#include <numbers>
#include <stdexcept>

using namespace dt;
using namespace dt::ops;

namespace
{
const memory_budget budget{ 1 << 20 };

void
expect (float actual, double expected, double tolerance = 2e-6)
{
  if (!(std::abs (actual - expected) <= tolerance))
    {
      std::cerr << "expected " << expected << ", got " << actual << '\n';
      throw std::runtime_error ("vignette sample");
    }
}

void
window_and_noise (backend device)
{
  const pixel_rect frame{ -21, 16, 127, 89 };
  const pixel_rect corner{ 79, 16, 27, 21 };
  for (const double scale : { 1., .5 })
    {
      auto input = image_buffer::allocate (
          frame, { color_model::rgb, channel_role::alpha }, { scale });
      for (int y = frame.y; y < frame.y + frame.height; ++y)
        for (int x = frame.x; x < frame.x + frame.width; ++x)
          for (int c = 0; c < 4; ++c)
            input (x, y, c) = .6f;
      vignette_settings p{ .scale = 50,
                           .falloff_scale = 100,
                           .brightness = -.75f,
                           .saturation = 0,
                           .center_x = .25f,
                           .center_y = -.375f,
                           .whratio = 1.4f };
      const auto run = [&] (const image_buffer &area)
        {
          auto result = cases::apply (p, area, device, budget, frame);
          if (result.stats.target != device)
            throw std::runtime_error ("unexpected backend fallback");
          return result.pixels;
        };
      const auto no_dither = run (input);
      for (const auto mode :
           { vignette_dither::off, vignette_dither::eight_bit,
             vignette_dither::sixteen_bit })
        {
          p.dithering = mode;
          const auto whole = run (input);
          const auto cropped = run (input.crop (corner));
          bool changed = false;
          double maximum_noise = 0;
          for (int y = corner.y; y < corner.y + corner.height; ++y)
            for (int x = corner.x; x < corner.x + corner.width; ++x)
              {
                const double sample_x = x - frame.x + .5 - scale / 2;
                const double sample_y = y - frame.y + .5 - scale / 2;
                const double distance = std::hypot (
                    2 * sample_x / frame.width - 1.25,
                    (2 * sample_y - .625 * frame.height) / (.6 * frame.width));
                const double t = std::clamp (distance - .5, 0., 1.);
                const double weight
                    = (1 - std::cos (t * std::numbers::pi)) / 2;
                expect (no_dither (x, y), .6 * (1 - .75 * weight));
                for (int c = 0; c < 3; ++c)
                  expect (cropped (x, y, c), whole (x, y, c), 1e-6);
                expect (cropped (x, y, 3), input (x, y, 3), 0);
                const double noise = whole (x, y) - no_dither (x, y);
                if (t == 0 || t == 1)
                  expect (float (noise), 0, 0);
                changed |= noise != 0;
                maximum_noise = std::max (maximum_noise, std::abs (noise));
              }
          const double amplitude = mode == vignette_dither::eight_bit ? 0x1p-8
                                   : mode == vignette_dither::sixteen_bit
                                       ? 0x1p-16
                                       : 0;
          if (changed != (amplitude > 0) || maximum_noise > amplitude)
            throw std::runtime_error (
                "dither outside its transition or amplitude");
        }
      edit image{};
      for (const auto mode :
           { vignette_dither::off, vignette_dither::eight_bit,
             vignette_dither::sixteen_bit })
        {
          p.dithering = mode;
          image.stack = { { instance_id{ 8 }, p } };
          if (*decode_edit (encode_edit (cases::valid (image))) != image)
            throw std::runtime_error ("dithered edit round trip");
        }
      if (cases::needs (p, frame, corner, scale) != corner
          || cases::scratch (p, corner.width * corner.height, frame, scale)
                 != 0)
        throw std::runtime_error ("vignette requires more than its tile");
    }
}

void
shape_and_color (backend device)
{
  constexpr pixel_rect frame{ 0, 0, 128, 64 };
  auto input = image_buffer::allocate (
      frame, { color_model::rgb, channel_role::alpha });
  constexpr float rgb[]{ -.25f, .5f, 2, .375f };
  for (int y = 0; y < frame.height; ++y)
    for (int x = 0; x < frame.width; ++x)
      for (int c = 0; c < 4; ++c)
        input (x, y, c) = rgb[c];

  vignette_settings p{ .scale = 0,
                       .falloff_scale = 100,
                       .brightness = .5f,
                       .saturation = .75f,
                       .autoratio = true,
                       .whratio = 1.37f };
  const auto run
      = [&] { return cases::apply (p, input, device, budget).pixels; };
  for (float shape : { 0.f, 1.f, 2.f, 5.f })
    {
      p.shape = shape;
      for (bool unbound : { true, false })
        {
          p.unbound = unbound;
          const auto output = run ();
          // opposite rectangular axes give the same normalized offsets at this
          // sample
          const double distance
              = .125 * std::pow (2., std::max (shape, .001f) / 2.);
          const double weight
              = (1 - std::cos (distance * std::numbers::pi)) / 2;
          const auto bound = [unbound] (double value)
            { return unbound ? value : std::clamp (value, 0., 1.); };
          double values[3];
          for (int c = 0; c < 3; ++c)
            values[c] = bound (rgb[c] + .5 * weight);
          const double mean = (values[0] + values[1] + values[2]) / 3;
          for (int c = 0; c < 3; ++c)
            expect (output (72, 36, c),
                    bound (values[c] + .75 * weight * (values[c] - mean)));
          for (int c = 0; c < 4; ++c)
            expect (output (64, 32, c), rgb[c], 0);
          expect (output (72, 36, 3), rgb[3], 0);
        }
    }

  p.autoratio = false;
  p.shape = 1;
  for (const auto ratio : { 0.f, .001f, 1.999f, 2.f })
    {
      p.whratio = ratio;
      const bool endpoint = ratio == 0 || ratio == 2;
      const auto output = run ();
      expect (output (65, 33), endpoint ? -.25 : 0, 0);
    }
  p.whratio = 1;
  p.falloff_scale = 0;
  p.brightness = -1;
  p.saturation = 0;
  p.unbound = true;
  const auto sharp = run ();
  expect (sharp (64, 32, 2), 2, 0);
  expect (sharp (65, 32, 2), 0, 0);

  // at half radius, straddle the first nonzero weight of the float cosine
  p.unbound = false;
  p.falloff_scale = 100;
  p.scale = 49.995f;
  expect (run () (96, 32, 2), 2, 0);
  p.scale = 49.99f;
  expect (run () (96, 32, 2), 1, 0);
}

void
stored_mask (backend device)
{
  const pixel_rect frame{ 0, 0, 86, 64 };
  const instance_id id{ 8 };
  const mask_id selection{ 1 };
  const auto &spec = operation ("vignette");
  const auto v = preset (spec.name, spec.presets.at (0));
  const auto p = v.as<vignette_settings> ();
  if (p.scale != 40 || p.falloff_scale != 100 || p.brightness != -1
      || p.saturation != .5f || !p.unbound || p.autoratio
      || p.dithering != vignette_dither::off)
    throw std::runtime_error ("incorrect lomo preset");
  auto input = image_buffer::allocate (
      frame, { color_model::rgb, channel_role::alpha });
  for (int y = 0; y < frame.height; ++y)
    for (int x = 0; x < frame.width; ++x)
      for (int c = 0; c < 4; ++c)
        input (x, y, c) = .5f;
  pinned_source source (std::array<std::uint8_t, 1>{ 1 });
  edit image{};
  image.source = source.id ();
  image.stack = { { id, v, true, selection } };
  image.masks.emplace (selection, mask{ id, .25f });
  const auto loaded = decode_edit (encode_edit (cases::valid (image)));
  if (*loaded != image)
    throw std::runtime_error ("masked preset round trip");
  revision_resources resources;
  resources.originals.emplace (source.id (), source);
  const auto request = capture_request (loaded, resources, { frame });
  input_facts facts{};
  facts.decoder = image_decoder::tiff;
  facts.full = facts.active = frame;
  facts.working = image.working;
  const decoded_image original{ source.id (), facts, input };
  for (const auto &out : { evaluate_photo (request, original).pixels,
                           evaluate_tiled (request, original, budget,
                                           { 17, 15, false, nullptr, device })
                               .pixels })
    {
      // the lomo effect is zero at the center and cosine-weighted towards
      // the corner; the constant mask applies exactly one quarter of it
      expect (out (43, 32), .5, 0);
      const double position = std::hypot (1., 32. / 43.) - .4;
      const double weight = (1 - std::cos (position * std::numbers::pi)) / 2;
      expect (out (0, 0), .5 * (1 - .25 * weight));
      expect (out (0, 0, 3), .5, 0);
    }

  auto bad = v;
  bad.fields.at ("whratio") = 2.01f;
  if (valid_operation (bad))
    throw std::runtime_error ("invalid ratio accepted");
  bad = v;
  bad.fields.at ("dithering") = std::int32_t (3);
  if (valid_operation (bad))
    throw std::runtime_error ("invalid dither mode accepted");
}
}

int
main (int argc, char **argv)
{
  const auto device = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  window_and_noise (device);
  shape_and_color (device);
  stored_mask (device);
}
