/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/demosaic/settings.h"
#include "ops/dither/settings.h"
#include "ops/exposure/settings.h"
#include "ops/highlights/process.h"
#include "ops/overlay/settings.h"
#include "ops/profile_gamma/settings.h"
#include "ops/rawprepare/settings.h"
#include "runtime/photo.h"
#include "tests/unit/OP_demosaic/fixtures.h"
#include "tests/unit/support/edits.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <source_location>

using namespace dt;
using namespace dt::ops;
using enum highlight_method;

static void
_check (bool ok, std::source_location at = std::source_location::current ())
{
  if (!ok)
    {
      std::cerr << at.file_name () << ':' << at.line () << '\n';
      std::exit (1);
    }
}

static void
_order ()
{
  const pinned_source source (std::array<std::uint8_t, 1>{ 34 });
  revision_resources resources;
  resources.originals.emplace (source.id (), source);
  static constexpr pixel_rect area{ 0, 0, 32, 32 };
  const input_facts camera{ .decoder = image_decoder::bayer,
                            .full = area,
                            .active = area,
                            .cfa = { { 0, 1, 1, 2 } },
                            .white = 1 };
  const decoded_image raw{
    source.id (), camera,
    image_buffer::allocate (area, { color_model::none, channel_role::sensor })
  };
  auto image = *initial_edit (raw);
  const auto h
      = std::ranges::find (image.stack, "highlights", [] (const instance &item)
                             { return item.params.name; });
  _check (h != image.stack.end ()
          && h->params.as<highlights_settings> ().mode == opposed);
  const auto id = h->id;
  _check (!move_instance (image, id));
  _check (!insert_default (image, { { 99 }, highlights_settings{} }));
  const sensor_levels levels{ 2, 1, 1.5f, 1 };
  image.stack.front ().params = rawprepare_settings{ levels };
  for (const auto method :
       { clip, lch, segments, laplacian, opposed, inpaint })
    {
      h->params = highlights_settings{ .mode = method,
                                       .clip = .7f,
                                       .combine = 5,
                                       .recovery = rebuild::generic,
                                       .strength = .6f,
                                       .iterations = 2 };
      const auto active = checked (validate_order (image));
      _check (*decode_edit (encode_edit (active)) == image);
      _check (camera_levels (active, original_frame (raw)) == levels);
    }
  const auto detached = checked (detach (checked (validate_order (image))));
  _check (std::ranges::none_of (
      detached->stack,
      [] (const instance &i) { return i.params.is<highlights_settings> (); }));

  edit rgb{};
  rgb.source = source.id ();
  rgb.stack.push_back ({ { 19 }, defaults ("velvia") });
  const auto added = checked (
      insert_default (rgb, { id, highlights_settings{ .clip = .63f } }));
  _check (added->stack.front ().id == id);
  const auto style
      = decode_fragment (encode_fragment (checked (detach (added))));
  _check (style->stack == added->stack);
  for (const auto &changed : { checked (append_fragment (image, style)),
                               checked (replace_operations (image, style)) })
    _check (find_instance (*changed, id)->params
            == style->stack.front ().params);
  render_options options{
    .region = area,
    .display = display_targets{ bind_target (rgb.output) },
    .channel = channel_view{ id, guide::candidate, mask_channel::red }
  };
  auto pixels = image_buffer::allocate (
      area, { color_model::rgb, channel_role::alpha });
  for (int y = 0; y < area.height; ++y)
    for (int x = 0; x < area.width; ++x)
      for (int c = 0; c < 4; ++c)
        pixels (x, y, c) = c == 3 ? .375f : .8f;
  const decoded_image linear{ source.id (),
                              { .decoder = image_decoder::jpeg,
                                .full = area,
                                .active = area,
                                .working = rgb.working },
                              pixels };
  _check (added.working_start () == 0);
  for (bool enabled : { true, false })
    {
      auto rgb_edit = *added;
      rgb_edit.stack.front ().enabled = enabled;
      const auto result = evaluate_photo (
          capture_request (checked (validate_order (rgb_edit)), resources,
                           options),
          linear);
      _check (result.channel
              && std::abs ((*result.channel) (2, 2) - .63f) < 1e-6f);
      _check (std::abs (result.pixels (2, 2) - (enabled ? .63f : .8f)) < 1e-6f
              && result.pixels (2, 2, 3) == .375f);
    }
  bool rejected = false;
  try
    {
      capture_request (checked (validate_order (image)), resources, options);
    }
  catch (const std::invalid_argument &)
    {
      rejected = true;
    }
  _check (rejected);
}

static void
_transfer ()
{
  static constexpr pixel_rect frame{ 0, 0, 64, 64 };
  const pinned_source source (std::array<std::uint8_t, 1>{ 7 });
  auto samples = image_buffer::allocate (
      frame, { color_model::none, channel_role::sensor });
  for (int y = 0; y < frame.height; ++y)
    for (int x = 0; x < frame.width; ++x)
      samples (x, y) = .72f;
  const input_facts sensor{ .decoder = image_decoder::bayer,
                            .full = frame,
                            .active = frame,
                            .cfa = { { 0, 1, 1, 2 } },
                            .white = 1 };
  const decoded_image raw{ source.id (), sensor, samples };
  revision_resources resources;
  resources.originals.emplace (source.id (), source);
  auto image = *initial_edit (raw);
  image.working = DT_COLORSPACE_LIN_REC709;
  image.output.type = DT_COLORSPACE_LIN_REC709;
  const auto mosaic = cases::step<demosaic_settings> (image).id;
  const auto highlight = cases::step<highlights_settings> (image).id;
  cases::step<highlights_settings> (image).params
      = highlights_settings{ .mode = clip, .clip = .18f };
  cases::step<exposure_settings> (image).params = exposure_settings{ .ev = 1 };
  constexpr instance_id transfer{ 51 }, layer{ 52 }, poster{ 53 };
  image = *checked (
      insert_default (image, { transfer, profile_gamma_settings{} }));
  const auto render = [&] (const edit &current)
    {
      const auto restored
          = decode_edit (encode_edit (checked (validate_order (current))));
      return evaluate_photo (capture_request (restored, resources, { frame }),
                             raw);
    };
  // clipping to .18 then exposing by one stop gives .36. the transfer
  // maps .18 to .5 and adds .1 per stop
  _check (std::abs (render (image).pixels (30, 30) - .6f) < 2e-4f);
  cases::step<highlights_settings> (image).enabled = false;
  _check (std::abs (render (image).pixels (30, 30) - .8f) < 2e-4f);
  cases::step<highlights_settings> (image).enabled = true;
  cases::step<profile_gamma_settings> (image).enabled = false;
  _check (std::abs (render (image).pixels (30, 30) - .36f) < 2e-4f);
  cases::step<profile_gamma_settings> (image).enabled = true;
  image = *checked (insert_instance (
      image, { layer, overlay_settings{ { {}, mosaic } } }, transfer));
  _check (std::abs (render (image).pixels (30, 30) - .5f) < 2e-4f);
  image.stack.push_back (
      { poster, dither_settings{ dither_method::posterize8 } });
  cases::step<overlay_settings> (image).enabled = false;
  const auto delivered = render (image);
  _check (delivered.output
          && std::abs (delivered.pixels (30, 30) - 4.f / 7) < 1e-6f);
  const auto fragment = checked (
      validate_fragment ({ { { { 1 }, highlights_settings{ .clip = .18f } },
                             { { 2 }, profile_gamma_settings{} } },
                           {} }));
  const auto legacy = checked (remove_instance (image, highlight));
  for (const auto &styled :
       { checked (append_fragment (*legacy, fragment)),
         checked (replace_operations (*legacy, fragment)) })
    {
      _check (styled->stack[styled.working_start () - 1].id == transfer);
      _check (render (*styled).pixels (30, 30) == delivered.pixels (30, 30));
    }
}

int
main (int argc, char **argv)
{
  _order ();
  _transfer ();
  const auto device = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  static constexpr pixel_rect area{ 3, 1, 132, 99 };
  input_facts camera{ .decoder = image_decoder::bayer,
                      .full = area,
                      .active = area,
                      .cfa = { { 0, 1, 1, 2 } } };
  const sensor_levels levels{ 1, 2, 2, 1 };
  const auto run
      = [&] (const image_buffer &input, highlights_settings p,
             highlight_mask mask = highlight_mask::off, bool raster = false)
    {
      const typed_settings view (highlights_view{ mask });
      const operation_context ctx{
        .frame = { tag<space::input> (area), 1, &camera },
        .window = tag<space::output> (area),
        .working = DT_COLORSPACE_LIN_REC709,
        .saturation = levels,
        .view = mask == highlight_mask::off ? nullptr : &view
      };
      const auto op = present (bind_operation (p));
      std::optional<image_buffer> plane;
      const auto output = run_device (
          device, memory_budget (SIZE_MAX), {},
          [&] (device_chain &chain)
            {
              auto result = apply_operation (chain, input, op, ctx);
              if (raster)
                {
                  plane = highlights_raster (chain, result, p, ctx);
                  chain.complete (*plane);
                }
              return result;
            });
      _check (output.stats.target == device && !output.stats.retry_code);
      return std::pair{ output.pixels, plane };
    };
  auto input = image_buffer::allocate (
      area, { color_model::none, channel_role::sensor });
  const auto fill = [&] (auto fn)
    {
      for (int y = area.y; y < area.y + area.height; ++y)
        for (int x = area.x; x < area.x + area.width; ++x)
          input (x, y) = fn (x, y);
    };
  fill ([] (int x, int) { return (x - 10) * .02f; });
  const auto [clipped, plane]
      = run (input, { .mode = clip }, highlight_mask::off, true);
  const auto plain = run (input, { .mode = clip }).first;
  const auto marked
      = run (input, { .mode = clip }, highlight_mask::clipped).first;
  for (int x = 3; x < 135; ++x)
    {
      _check (plain (x, 20) == std::min (1.f, input (x, 20))
              && clipped (x, 20) == plain (x, 20));
      _check (marked (x, 20)
              == (input (x, 20) < (x % 2 ? 2.f : 1.f) ? .2f * input (x, 20)
                                                      : 1.f));
    }
  for (int x : { 40, 58, 64, 75, 104 })
    {
      double sum = 0, total = 0;
      for (int j = -4; j <= 4; ++j)
        for (int i = -4; i <= 4; ++i)
          if (int d = i * i + j * j; d <= 20)
            {
              const double weight = std::exp (-.5 * d);
              total += weight;
              if (!(j % 2) && !((x + i) % 2))
                sum += weight
                       * std::max (0.,
                                   (std::min (1., (x + i - 10) * .02) - .95)
                                       / .95);
            }
      _check (std::abs ((*plane) (x, 20) - sum / total) < 1e-6);
    }
  for (bool xtrans : { false, true })
    {
      if (xtrans)
        {
          camera.decoder = image_decoder::xtrans;
          camera.xtrans = cases::fuji;
        }
      fill ([] (int, int) { return .99f; });
      const int red_x = xtrans ? 38 : 40;
      const auto marked_at = [&] (highlight_method method)
        {
          const auto shown
              = run (input, { .mode = method }, highlight_mask::clipped).first;
          return shown (red_x, 30);
        };
      _check (marked_at (opposed) == 1 && marked_at (segments) == 1);
      _check (marked_at (lch) < .2f && marked_at (clip) < .2f);
      _check ((marked_at (laplacian) == 1) == xtrans);
      // 568e41788a src/iop/hlreconstruct/{lch,inpaint}.c at y=42, x=50..54
      fill ([] (int x, int y) { return ((137 * x + 79 * y) % 193) * .0125f; });
      const auto chroma
          = xtrans ? std::array{ 2.125f, 1.9958334f, 1.9958334f, 1.9625001f,
                                 1.83635116f }
                   : std::array{ 1.6336323f, 1.1890651f, .641592324f,
                                 1.62957537f, 1.4761399f };
      const auto interpolation
          = xtrans
                ? std::array{ .888233423f, .95f, .25f, 1.9625f, 1.26250005f }
                : std::array{ .799380183f, .95f, .25f, 1.9625f, 1.89269876f };
      const auto measured_chroma = run (input, { .mode = lch }).first;
      const auto measured_color = run (input, { .mode = inpaint }).first;
      for (int i = 0; i < 5; ++i)
        {
          _check (std::abs (measured_chroma (50 + i, 42) - chroma[i]) < 2e-6);
          _check (std::abs (measured_color (50 + i, 42) - interpolation[i])
                  < 2e-6);
        }
      fill ([] (int, int) { return .125f; });
      for (auto method : { opposed, lch, inpaint, laplacian, segments })
        {
          const auto part
              = run (input, { .mode = method, .iterations = 2 }).first;
          _check (part (40, 30) == .125f && part (3, 1) == .125f);
        }
      fill (
          [&] (int x, int y)
            {
              const int color
                  = xtrans ? cases::fuji[(y % 6) * 6 + x % 6] : x % 2 + y % 2;
              return color == 0 ? 1.1f : 1.6f;
            });
      const auto repaired = run (input, { .mode = opposed }).first;
      _check (std::abs (repaired (red_x, 30) - 1.6f) < 2e-5);
      if (!xtrans)
        {
          // in a flat unclipped rim the candidate has the rim's chroma
          fill (
              [] (int x, int y)
                {
                  const bool red = !(x % 2 || y % 2);
                  const bool center = x >= 32 && x < 102 && y >= 22 && y < 72;
                  return center ? (red ? 1.1f : .7f) : (red ? .8f : .3f);
                });
          const auto selected
              = run (input,
                     { .mode = segments, .combine = 4, .candidating = 1.f })
                    .first;
          const auto base = std::cbrt (.7) + std::cbrt (.8) - std::cbrt (.3);
          _check (std::abs (selected (62, 40) - base * base * base) < 2e-5);
          const auto ignored
              = run (input,
                     { .mode = segments, .combine = 4, .candidating = 0.f })
                    .first;
          _check (selected (62, 40) > ignored (62, 40));
        }
      // a narrow strip has no deep interior to rebuild
      fill (
          [] (int x, int y)
            { return x >= 32 && x < 102 && y >= 37 && y < 45 ? 2.4f : .45f; });
      const auto strip = run (input, { .mode = segments,
                                       .candidating = 0,
                                       .recovery = rebuild::small,
                                       .strength = .5f })
                             .first;
      _check (strip (62, 40) == 2.4f);
      fill (
          [] (int x, int y)
            { return x >= 32 && x < 102 && y >= 22 && y < 72 ? 2.4f : .45f; });
      const auto seg
          = run (input, { .mode = segments }, highlight_mask::combine).first;
      _check (seg (62, 40) >= .6f && seg (10, 10) <= .2f);
      const auto fallback
          = run (input, { .mode = segments }, highlight_mask::candidating)
                .first;
      _check (fallback (62, 40) <= .2f);
      for (const auto mode :
           { rebuild::small, rebuild::large, rebuild::generic,
             rebuild::flat_small, rebuild::flat_large, rebuild::flat_generic })
        {
          const highlights_settings p{ .mode = segments,
                                       .recovery = mode,
                                       .strength = .75f,
                                       .noise_level = .04f };
          const auto a = run (input, p).first, b = run (input, p).first;
          _check (a (62, 40) > 2.4f && a (62, 40) == b (62, 40)
                  && a (10, 10) == .45f);
          const auto recovery = run (input, p, highlight_mask::strength).first;
          _check (recovery (62, 40) > .2f);
        }
      if (!xtrans)
        {
          const auto rebuilt = run (input, { .mode = laplacian,
                                             .iterations = 2,
                                             .solid_color = .5f })
                                   .first;
          _check (std::isfinite (rebuilt (62, 40))
                  && rebuilt (10, 10) == .45f);
        }
    }
  camera.decoder = image_decoder::jpeg;
  camera.xtrans.reset ();
  auto rgb = image_buffer::allocate (
      area, { color_model::rgb, channel_role::alpha });
  for (int y = 1; y < 100; ++y)
    for (int x = 3; x < 135; ++x)
      for (int k = 0; k < 4; ++k)
        rgb (x, y, k) = k - .5f;
  const auto out = run (rgb, { .mode = laplacian, .clip = .75f }).first;
  _check (out (3, 1, 0) == -.5f && out (3, 1, 1) == .5f
          && out (3, 1, 2) == .75f && out (3, 1, 3) == 2.5f);
  _check (!valid_operation (highlights_settings{ .clip = 2.01f }));
  _check (!valid_operation (highlights_settings{ .iterations = 0 }));
}
