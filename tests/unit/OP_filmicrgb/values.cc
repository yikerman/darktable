/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/input.h"
#include "ir/edit_codec.h"
#include "ops/filmicrgb/settings.h"
#include "runtime/frame_output.h"
#include "runtime/point.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/operations.h"
#include "tests/unit/support/render.h"

#include <cmath>
#include <cstdio>

using namespace dt;
using namespace dt::ops;

namespace
{
using rgb = std::array<float, 3>;
constexpr rgb colors[] = { { 0, 0, 0 },       { .1845f, .1845f, .1845f },
                           { 1, 1, 1 },       { 10, 10, 10 },
                           { .5f, .1f, .2f }, { 3, .01f, .1f },
                           { .03f, 3, .1f },  { .03f, .1f, 3 } };

image_buffer
_chart ()
{
  auto input = image_buffer::allocate (
      { 0, 0, 16, 4 }, { color_model::rgb, channel_role::alpha });
  for (int i = 0; i < 64; ++i)
    {
      for (int c = 0; c < 3; ++c)
        input (i % 16, i / 16, c)
            = i < 8 ? colors[i][c] : i / (10.f * (1 + c));
      input (i % 16, i / 16, 3) = i / 64.f;
    }
  return input;
}

void
_check (const image_buffer &image, int i, rgb expected)
{
  for (int c = 0; c < 3; ++c)
    if (const float value = image (i % 16, i / 16, c);
        !(std::abs (value - expected[c]) < .0001f))
      {
        std::fprintf (stderr,
                      "patch %d, channel %d: expected %.9g, saw %.9g\n", i, c,
                      expected[c], value);
        throw std::runtime_error ("filmic patch mismatch");
      }
}
}

int
main (int argc, char **argv)
{
  const auto device = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  auto input = _chart ();
  auto context = cases::context_of (input, {}, DT_COLORSPACE_LIN_REC2020);
  const auto srgb
      = bind_target ({ DT_COLORSPACE_SRGB, "", DT_INTENT_PERCEPTUAL, 0, 203 });
  context.delivery = &srgb;
  const auto apply = [&] (const filmicrgb_settings &p)
    {
      auto result = run_operation (input, present (bind_operation (p)),
                                   context, device, memory_budget (SIZE_MAX));
      if (result.stats.retry_code)
        throw std::runtime_error ("device failed");
      return result.pixels;
    };

  // 568e41788a filmicrgb.c:2099, linear Rec.2020 input to sRGB primaries,
  // 16x4 ramp above. one RGB and one ratio pass with each noise distribution
  constexpr rgb patches[] = { { .41981688f, .10372064f, .18274471f },
                              { .44614848f, .13005221f, .20907627f },
                              { .46737748f, .13624045f, .21902472f },
                              { .45224148f, .09044826f, .18089659f },
                              { .44089800f, .09361304f, .18043427f } };
  constexpr rgb clipped[] = { { .58513314f, .57198638f, .95478118f },
                              { .58839387f, .57254988f, .95488507f },
                              { .58707648f, .57259905f, .95486796f },
                              { .59460068f, .578668f, .95553589f } };
  constexpr rgb gradient[] = { { .89708918f, .74680501f, .69671059f },
                               { .89584410f, .74405998f, .69047475f },
                               { .89241850f, .73564368f, .68028140f },
                               { .88608623f, .71920246f, .66857076f } };
  for (int i = 0; i < 9; ++i)
    {
      filmicrgb_settings p;
      p.version = filmic_science (std::min (i, 4));
      p.enable_highlight_reconstruction = i >= 5;
      if (i == 5)
        p.noise_level = 0;
      if (i >= 6)
        p.noise_distribution = filmic_noise (i - 6);
      const auto out = apply (p);
      for (int k = 0; k < 64; ++k)
        {
          if (out (k % 16, k / 16, 3) != k / 64.f)
            return 1;
        }
      if (i < 5)
        _check (out, 4, patches[i]);
      else
        {
          _check (out, 7, clipped[i - 5]);
          _check (out, 31, gradient[i - 5]);
        }
    }
  const typed_settings diagnostic (filmicrgb_view{});
  context.view = &diagnostic;
  const auto mask = apply ({});
  // transition 3 gives feather 2^(12/3), white is 4 stops above gray
  const float feather = 16, threshold = .1845f * 16;
  for (int i = 0; i < 64; ++i)
    {
      float sum = 0;
      for (int k = 0; k < 3; ++k)
        {
          const float channel = input (i % 16, i / 16, k);
          sum += channel * channel;
        }
      const float weight
          = 1 / (1 + std::exp2 (feather * (1 - std::sqrt (sum) / threshold)));
      _check (mask, i, { weight, weight, weight });
    }
  const auto steep = apply ({ .reconstruct_feather = .25f });
  _check (steep, 0, { 0, 0, 0 });
  _check (steep, 3, { 1, 1, 1 });
  context.view = nullptr;
  const auto normal = apply ({});
  _check (normal, 0, { .00015176f, .00015176f, .00015176f });
  _check (normal, 2, { .70630288f, .70630288f, .70630288f });
  _check (normal, 5, { .68826675f, .21472636f, .22898008f });
  _check (normal, 6, { .84931493f, .98234665f, .85244983f });
  const auto identity = apply ({ .enable_highlight_reconstruction = true,
                                 .reconstruct_feather = .25f,
                                 .reconstruct_structure_vs_texture = 100,
                                 .high_quality_reconstruction = 0,
                                 .noise_level = 0 });
  for (int i = 0; i < 64; ++i)
    for (int c = 0; c < 4; ++c)
      if (identity (i % 16, i / 16, c) != normal (i % 16, i / 16, c))
        return 12;
  for (auto shape :
       { filmic_curve::hard, filmic_curve::soft, filmic_curve::safe })
    {
      filmicrgb_settings p;
      p.shadows = p.highlights = shape;
      p.latitude = 35;
      p.balance = 17;
      auto image = apply (p);
      _check (image, 1, { .1845f, .1845f, .1845f });
      _check (image, 3, { 1, 1, 1 });
    }
  filmicrgb_settings p;
  p.tune (filmic_pick::levels, 0, .1845f / 16, 1.476f);
  if (p.white_point_source != 3 || p.black_point_source != -4
      || std::abs (std::pow (4.f / 7, p.output_power) - .1845f) > 1e-6f)
    return 2;
  p.security_factor = 50;
  auto old = p;
  old.security_factor = 0;
  p.changed ("security_factor", old);
  if (p.white_point_source != 4.5f || p.black_point_source != -6)
    return 3;
  if (valid_operation (filmicrgb_settings{ .reconstruct_feather = 0 }))
    return 4;
  const auto &spec = operation ("filmicrgb");
  preset_context raw{};
  raw.kind = input_kind::bayer;
  raw.scene = true;
  raw.exposure_bias = -.3f;
  const operation_values sensor{ spec.name, spec.preferred (raw) };
  if (!spec.presets.empty () || sensor.get ("black_point_source") != -7.5f
      || sensor.get ("white_point_source") != 4.8f)
    return 5;
  const auto wide = bind_target (
      { DT_COLORSPACE_LIN_REC2020, "", DT_INTENT_PERCEPTUAL, 0, 203 });
  const auto high = bind_target (
      { DT_COLORSPACE_LIN_REC2020, "", DT_INTENT_PERCEPTUAL, 0, 406 });
  context.delivery = &wide;
  const auto wide_result = apply ({});
  if (std::abs (wide_result (5, 0, 0) - normal (5, 0, 0)) < .01f)
    return 6;
  context.delivery = &high;
  const auto high_result = apply ({});
  for (int i = 0; i < 64; ++i)
    for (int c = 0; c < 4; ++c)
      if (wide_result (i % 16, i / 16, c) != high_result (i % 16, i / 16, c))
        return 7;
  const auto matrix = delivery_primaries (
      bind_target ({ DT_COLORSPACE_FILE, "", DT_INTENT_PERCEPTUAL, 0, 203 },
                   builtin_icc (DT_COLORSPACE_SRGB)));
  if (!matrix || std::abs (matrix->to_xyz[4] - .71691f) > .0001f)
    return 8;
  const auto camera = pinned_source (std::array<std::uint8_t, 1>{ 1 });
  revision_resources resources;
  resources.originals.emplace (camera.id (), camera);
  edit e{};
  e.source = camera.id ();
  e.output = wide.settings;
  e.stack.push_back ({ instance_id{ 1 }, operation_values (p) });
  const auto root = cases::valid (e);
  if (*decode_edit (encode_edit (root)) != e)
    return 9;
  render_options options{ input.bounds (), input.grid (),
                          render_purpose::preview };
  options.display = display_targets{ wide };
  const auto first = capture_request (root, resources, options);
  const auto scene
      = evaluate_photo (first, cases::rgb_original (camera.id (), input));
  options.display = display_targets{ high };
  const auto second = capture_request (root, resources, options);
  const auto other
      = evaluate_photo (second, cases::rgb_original (camera.id (), input));
  if (scene.pixels (5, 0, 0) != other.pixels (5, 0, 0))
    return 10;
  const auto converted = [&] (const bound_target &delivery)
    {
      options.display = display_targets{ high, delivery };
      auto request = capture_request (root, resources, options);
      auto light = scene;
      light.pixels = input;
      return make_frame (*request, light).pixels (5, 0, 0);
    };
  if (std::abs (converted (wide) - 1) > 1e-5f
      || std::abs (converted (high) - 2) > 1e-5f)
    return 11;

  for (int x = 0; x < 16; ++x)
    input (x, 0, 0) = 1e9f;
  const auto noisy
      = apply ({ .grey_point_source = .1f,
                 .enable_highlight_reconstruction = true,
                 .custom_grey = true,
                 .noise_level = 6,
                 .noise_distribution = filmic_noise::poissonian });
  for (int i = 0; i < 64; ++i)
    for (int c = 0; c < 3; ++c)
      if (!std::isfinite (noisy (i % 16, i / 16, c)))
        return 13;
}
