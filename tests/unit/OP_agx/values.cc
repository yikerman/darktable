/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/agx/settings.h"
#include "runtime/tiles.h"
#include "tests/laws/pictures.hpp"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/operations.h"

#include <algorithm>
#include <cmath>
#include <source_location>
#include <stdexcept>

using namespace dt;
using namespace dt::ops;

static void
_check (bool ok, std::source_location at = std::source_location::current ())
{
  if (!ok)
    throw std::runtime_error ("failed AgX check at line "
                              + std::to_string (at.line ()));
}

static void
_grids ()
{
  const auto delivery
      = bind_target ({ DT_COLORSPACE_SRGB, "", DT_INTENT_PERCEPTUAL, 0, 203 });
  auto grade = [&] (const agx_settings &p, const image_buffer &input)
    {
      auto context = cases::context_of (input);
      context.delivery = &delivery;
      return run_operation (input, present (bind_operation (p)), context,
                            backend::cpu, memory_budget (SIZE_MAX))
          .pixels;
    };
  auto smooth = [&] (int width, double scale)
    {
      auto input = laws::smooth (laws::dice (1096), { 0, 0, width, width },
                                 { color_model::rgb, channel_role::alpha },
                                 { scale });
      return grade ({}, input);
    };
  const auto a = laws::halved (smooth (160, 1)), b = smooth (80, .5);
  _check (laws::most_differ_by (a, b, b.bounds ()) < .001f);

  // seed 1096. the inverse primary matrix has condition number 1943.
  // barycentric intersections and a 70-digit sigmoid give these values
  const agx_settings p{
    .white_ev = 5.6615167f,
    .pivot_x = .8189085f,
    .pivot_y = 1,
    .contrast = .53198063f,
    .toe_power = 7.1511292f,
    .black = .05947411f,
    .auto_gamma = true,
    .brightness = 1.9681454f,
    .saturation = 1.3444314f,
    .preserve_hue = .29945335f,
    .primaries = { .base = agx_base::working,
                   .inset = { .2946245f, .25861925f, .57390755f },
                   .rotation = { .3081745f, -.02108586f, -.2627723f },
                   .boost = 2,
                   .reversal = .8145887f,
                   .outset = { .50065786f, .99f, 0 },
                   .unrotation = { -.15352188f, .5236f, .34422356f } }
  };
  using rgb = std::array<float, 3>;
  constexpr std::array samples{ rgb{ .6536836f, .7296166f, .5970625f },
                                rgb{ .3560623f, .64812034f, .5351733f },
                                rgb{ .226381f, .51501f, .29919004f } };
  constexpr std::array expected{ rgb{ .92269226f, 1.1463968f, 2.32426256f },
                                 rgb{ .91677886f, -1.27754983f, -1.39423853f },
                                 rgb{ .90293857f, -.42962786f, .6345069f } };
  auto apply = [&] (double scale)
    {
      auto in = image_buffer::allocate (
          { 0, 0, 3, 1 }, { color_model::rgb, channel_role::alpha },
          { scale });
      for (int i = 0; i < 3; ++i)
        {
          for (int c = 0; c < 3; ++c)
            in (i, 0, c) = samples[i][c];
          in (i, 0, 3) = 1;
        }
      return grade (p, in);
    };
  const auto full = apply (1), half = apply (.5);
  for (int i = 0; i < 3; ++i)
    for (int c = 0; c < 3; ++c)
      {
        _check (full (i, 0, c) == half (i, 0, c));
        _check (std::abs (full (i, 0, c) - expected[i][c]) < .0005f);
      }
}

static void
_monitor ()
{
  pinned_source source (std::array<std::uint8_t, 1>{ 4 });
  revision_resources resources;
  resources.originals.emplace (source.id (), source);
  edit image{};
  image.source = source.id ();
  image.output
      = { DT_COLORSPACE_LIN_REC709, "", DT_INTENT_PERCEPTUAL, 0, 406 };
  image.stack
      = { { { 1 },
            agx_settings{ .primaries = { .base = agx_base::output } } } };
  const auto root = cases::valid (image);
  constexpr pixel_rect bounds{ 0, 0, 3, 1 };
  auto input
      = laws::uniform (bounds, { color_model::rgb, channel_role::alpha }, 2);
  input_facts facts{};
  facts.decoder = image_decoder::tiff;
  facts.full = facts.active = bounds;
  facts.working = image.working;
  const decoded_image original{ source.id (), facts, input };
  auto render = [&] (float peak)
    {
      const auto monitor = bind_target (
          { DT_COLORSPACE_LIN_REC2020, "", DT_INTENT_PERCEPTUAL, 0, peak });
      const auto request = capture_request (
          root, resources,
          { .region = bounds, .display = display_targets{ monitor } });
      _check (request->delivery.settings == image.output);
      return evaluate_tiled (request, original, memory_budget{ 4096 },
                             { 2, 1 })
          .pixels;
    };
  const auto sdr = render (203), hdr = render (1000);
  for (int c = 0; c < 4; ++c)
    _check (sdr (1, 0, c) == hdr (1, 0, c));
}

int
main (int argc, char **argv)
{
  const auto device = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  _grids ();
  _monitor ();
  constexpr int steps = 400;
  constexpr std::array gray{ -.02f, 0.f, .045f, .18f, .36f, .72f, 1.f, 2.f };
  auto input = image_buffer::allocate (
      { 0, 0, steps + 1, 1 }, { color_model::rgb, channel_role::alpha });
  for (int i = 0; i <= steps; ++i)
    {
      for (int c = 0; c < 3; ++c)
        input (i, 0, c) = .18f * std::exp2 ((i - 200) / 10.f);
      input (i, 0, 3) = i / 400.f;
    }
  auto run =
      [&] (const agx_settings &p, float peak,
           dt_colorspaces_color_profile_type_t type = DT_COLORSPACE_LIN_REC709)
    {
      auto context = cases::context_of (input, {}, DT_COLORSPACE_LIN_REC2020);
      const auto delivery
          = bind_target ({ type, "", DT_INTENT_PERCEPTUAL, 0, peak });
      context.delivery = &delivery;
      auto out = run_operation (input, present (bind_operation (p)), context,
                                device, memory_budget (SIZE_MAX));
      _check (out.stats.target == device);
      for (int i = 0; i <= steps; ++i)
        {
          _check (out.pixels (i, 0, 3) == input (i, 0, 3));
          for (int c = 0; c < 3; ++c)
            _check (std::isfinite (out.pixels (i, 0, c)));
        }
      return out.pixels;
    };
  for (auto p :
       { agx_settings{}, agx_settings{ .contrast = .1f },
         agx_settings{ .above = .4f, .below = .2f, .auto_gamma = true } })
    for (float peak : { 203.f, 406.f, 1000.f })
      {
        const auto out = run (p, peak);
        for (int i = 1; i <= steps; ++i)
          for (int c = 0; c < 3; ++c)
            _check (out (i, 0, c) >= out (i - 1, 0, c) - 1e-5f);
        _check (std::abs (out (200, 0, 0) - .18f) < 3e-6f);
        _check (std::abs (out (steps, 0, 0) - peak / 203) < 2e-5f);
      }

  // 568e41788a, retirement-reference/checks.txt:1-3, rounded to 5 decimals
  for (int i = 0; i < int (gray.size ()); ++i)
    for (int c = 0; c < 3; ++c)
      input (i, 0, c) = gray[i];
  const auto sdr = run ({}, 203), hdr = run ({}, 406);
  constexpr std::array low{
    0., 0., .02731, .18, .37347, .60977, .71093, .86258
  };
  constexpr std::array high{ 0.,     0.,     .02732,  .18,
                             .41515, .86613, 1.13404, 1.60495 };
  for (int i = 0; i < int (gray.size ()); ++i)
    for (int c = 0; c < 3; ++c)
      {
        _check (std::abs (sdr (i, 0, c) - low[i]) < 1e-5);
        _check (std::abs (hdr (i, 0, c) - high[i]) < 1e-5);
      }

  auto endpoint = run ({ .lift = -1 }, 203);
  _check (std::abs (endpoint (steps, 0, 0) - 1) < 1e-5);
  _check (endpoint (200, 0, 0) == 0);
  run ({ .gamma = 100, .slope = 10, .brightness = 0, .saturation = 10 }, 203);

  for (int c = 0; c < 3; ++c)
    {
      input (0, 0, c) = -6.6315f;
      input (1, 0, c) = 0;
      input (2, 0, c) = .6f;
    }
  const auto neutral = run ({ .black_ev = -20,
                              .pivot_y = .89f,
                              .brightness = 2,
                              .primaries = { .base = agx_base::srgb } },
                            203);
  const auto shadows = run ({ .white_ev = 20,
                              .pivot_x = .49705383f,
                              .pivot_y = .8990248f,
                              .contrast = 4.1791697f,
                              .white = .6114155f,
                              .below = .33968493f,
                              .auto_gamma = true },
                            203);
  const auto shallow
      = run ({ .black_ev = -1, .pivot_x = .125f, .gamma = .01f }, 203);
  for (int c = 0; c < 3; ++c)
    {
      _check (neutral (0, 0, c) == neutral (1, 0, c));
      _check (shadows (1, 0, c) == 0);
      // (1 - ((1 - x) / .875) ^ (.875 * slope)) ^ .01 in double precision
      _check (std::abs (shallow (2, 0, c) - .90320672f) < 3e-6f);
    }

  input (0, 0, 0) = 2;
  input (0, 0, 1) = .15f;
  input (0, 0, 2) = -.1f;
  const auto bright
      = run ({ .gamma = 50,
               .slope = 2,
               .brightness = .15f,
               .primaries = { .base = agx_base::working, .disabled = true } },
             203);
  _check (bright (0, 0, 0) > 1e38f);
  _check (std::abs (bright (0, 0, 2)) < .01f * bright (0, 0, 0));
  auto diff = [] (const image_buffer &a, const image_buffer &b)
    {
      float maximum = 0;
      for (int c = 0; c < 3; ++c)
        maximum = std::max (maximum, std::abs (a (0, 0, c) - b (0, 0, c)));
      return maximum;
    };
  agx_settings p;
  p.primaries.base = agx_base::output;
  const auto narrow = run (p, 406);
  const auto wide = run (p, 406, DT_COLORSPACE_LIN_REC2020);
  _check (diff (narrow, wide) > .01f);
  p.primaries.base = agx_base::srgb;
  _check (diff (narrow, run (p, 406, DT_COLORSPACE_LIN_REC2020)) < 1e-6f);
  p.primaries.base = agx_base::working;
  _check (diff (wide, run (p, 406)) < 1e-6f);
  for (auto base :
       { agx_base::display_p3, agx_base::adobe_rgb, agx_base::rec2020 })
    {
      p.primaries.base = base;
      p.primaries.reverse = true;
      const auto restored = run (p, 406);
      p.primaries.reverse = false;
      p.primaries.set_from_above ();
      _check (diff (restored, run (p, 406)) < 1e-6f);
      p.primaries.disabled = true;
      const auto off = run (p, 406);
      _check (diff (off, restored) > .01f);
      p.primaries = {};
    }

  const auto &spec = operation ("agx");
  _check (spec.uses_target && spec.presets.size () == 6);
  for (const auto &preset : spec.presets)
    {
      const operation_values values{ "agx", preset.fields };
      edit image{};
      image.stack = { { { 1 }, values } };
      _check (*decode_edit (encode_edit (cases::valid (image))) == image);
      run (values.as<agx_settings> (), 406);
    }
  p.white_ev = 0;
  _check (!valid_operation (p));
}
