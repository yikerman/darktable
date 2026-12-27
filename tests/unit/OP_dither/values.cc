/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/dither/process.h"
#include "runtime/tiles.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/operations.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>

using namespace dt;
using namespace dt::ops;

static image_buffer
_gradient (int width, int height, double scale = 1)
{
  auto image = image_buffer::allocate (
      { -3, 11, width, height }, { color_model::rgb, channel_role::alpha },
      { scale });
  for (int j = 0; j < height; ++j)
    for (int i = 0; i < width; ++i)
      for (int c = 0; c < 4; ++c)
        image (i - 3, j + 11, c)
            = .32513f + .33501f * float (i) / float (width)
              + .11493f * float (j) / float (height) - .09517f * float (c);
  return image;
}

static float
_nearest (float sample, int steps)
{
  const float code = sample * float (steps);
  const float lo = std::floor (code);
  return (code - lo > .5f ? lo + 1 : lo) / float (steps);
}

// independent scatter oracle in the reference's raster order.
static image_buffer
_diffusion (const image_buffer &input, int steps, bool gray,
            const image_buffer *observed = nullptr)
{
  const auto bounds = input.bounds ();
  auto output
      = image_buffer::allocate (bounds, input.format (), input.grid ());
  for (int y = bounds.y; y < bounds.y + bounds.height; ++y)
    for (int x = bounds.x; x < bounds.x + bounds.width; ++x)
      for (int c = 0; c < 4; ++c)
        output (x, y, c) = c == 3 ? input (x, y, c)
                                  : std::clamp (input (x, y, c), 0.f, 1.f);

  struct neighbor
  {
    int x, y;
    float weight;
  };
  constexpr neighbor forward[]{ { 1, 0, 7.f / 16 },
                                { -1, 1, 3.f / 16 },
                                { 0, 1, 5.f / 16 },
                                { 1, 1, 1.f / 16 } };
  const bool diffuse = bounds.width >= 3 && bounds.height >= 3;
  for (int y = bounds.y; y < bounds.y + bounds.height; ++y)
    for (int x = bounds.x; x < bounds.x + bounds.width; ++x)
      {
        const float luma = .30f * output (x, y, 0) + .59f * output (x, y, 1)
                           + .11f * output (x, y, 2);
        for (int c = 0; c < 3; ++c)
          {
            const auto sample = output (x, y, c);
            const float value = gray ? luma : sample;
            auto quantized = _nearest (value, steps);
            // rounding the propagated error can change a 16-bit tie. verify
            // the chosen code and scatter its error to the next samples
            if (observed && steps == 65535)
              {
                const float code = _nearest ((*observed) (x, y, c), steps);
                if (std::abs (code - value)
                    <= .5f / steps
                           + 2 * std::numeric_limits<float>::epsilon ())
                  quantized = code;
              }
            output (x, y, c) = quantized;
            if (diffuse)
              for (const auto [dx, dy, weight] : forward)
                if (contains (bounds, pixel_rect{ x + dx, y + dy, 1, 1 }))
                  output (x + dx, y + dy, c) += (sample - quantized) * weight;
          }
      }
  return output;
}

static void
_compare (const image_buffer &actual, const image_buffer &expected)
{
  const auto b = expected.bounds ();
  if (actual.bounds () != b || actual.format () != expected.format ()
      || actual.grid () != expected.grid ())
    throw std::runtime_error ("dither changes image layout");
  for (int y = b.y; y < b.y + b.height; ++y)
    for (int x = b.x; x < b.x + b.width; ++x)
      for (int c = 0; c < 4; ++c)
        if (std::abs (actual (x, y, c) - expected (x, y, c))
            > (c == 3 ? 0.f : 1.e-7f))
          throw std::runtime_error ("dither sample at " + std::to_string (x)
                                    + "/" + std::to_string (y) + "/"
                                    + std::to_string (c));
}

static void
_regional_dispatch (const image_buffer &input, backend device)
{
  const auto bounds = input.bounds ();
  const pixel_rect region{ bounds.x + 3, bounds.y + 2, 4, 5 };
  const operation_values p = dither_settings{ dither_method::fs2_rgb };
  const auto scratch = std::size_t (3 * sizeof (float)) * (bounds.width + 2)
                       * (bounds.height + 1);
  if (cases::needs (p, bounds, region) != bounds
      || cases::scratch (p, std::size_t (bounds.width) * bounds.height, bounds)
             != scratch)
    throw std::runtime_error ("dither scan footprint");

  const pinned_source source (std::array<std::uint8_t, 1>{ 1 });
  revision_resources resources;
  resources.originals.emplace (source.id (), source);
  edit image{};
  image.source = source.id ();
  image.output.type = image.working;
  image.stack = { { instance_id{ 3 }, p } };
  input_facts facts{};
  facts.decoder = image_decoder::tiff;
  facts.full = facts.active = bounds;
  facts.working = image.working;
  const decoded_image original{ source.id (), facts, input };
  tile_stats stats;
  const auto result = evaluate_tiled (
      capture_request (cases::valid (image), resources, { region }), original,
      memory_budget (1 << 20), { 2, 2, false, &stats, device });
  if (!stats.whole_frame || stats.tiles != 1
      || stats.max_input_pixels != std::size_t (bounds.width) * bounds.height
      || (device != backend::cpu && stats.device_tiles != 1))
    throw std::runtime_error ("dither restarted its scan within a region");
  _compare (result.pixels, _diffusion (input, 3, false).crop (region));
}

int
main (int argc, char **argv)
{
  const auto device = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  const auto output = [&] (const image_buffer &input, dither_settings p,
                           const render_options &options = {},
                           std::optional<pixel_rect> bounds = {})
    {
      const auto result = run_device (
          device, memory_budget (1 << 20), {},
          [&] (device_chain &chain)
            {
              return dither_output (
                  chain, input, p,
                  cases::frame_of (bounds.value_or (input.bounds ()),
                                   input.grid ().scale),
                  options);
            });
      if (result.stats.target != device)
        throw std::runtime_error ("dither fell back to the CPU");
      return result.pixels;
    };

  struct palette
  {
    dither_method method;
    int steps;
    bool gray;
    int reduced;
  };
  constexpr palette palettes[]{ { dither_method::fs1_gray, 1, true, 9 },
                                { dither_method::fs1_rgb, 1, false, 3 },
                                { dither_method::fs2_gray, 3, true, 3 },
                                { dither_method::fs2_rgb, 3, false, 3 },
                                { dither_method::fs4_gray, 15, true, 135 },
                                { dither_method::fs4_rgb, 15, false, 15 },
                                { dither_method::fs6_gray, 63, true, 255 },
                                { dither_method::fs8_rgb, 255, false, 255 },
                                { dither_method::fs16_rgb, 65535, false,
                                  65535 } };
  const auto odd = _gradient (5, 7), wavefront = _gradient (35, 21),
             narrow = _gradient (2, 6), reduced = _gradient (7, 6, .25);
  _regional_dispatch (wavefront, device);
  render_options exporting{ .region = odd.bounds (),
                            .purpose = render_purpose::export_file };
  const auto check_scan = [] (const image_buffer &image, int steps, bool gray,
                              const image_buffer &actual)
    { _compare (actual, _diffusion (image, steps, gray, &actual)); };
  for (const auto [method, steps, gray, view_steps] : palettes)
    {
      for (const auto *image : { &odd, &wavefront, &narrow })
        check_scan (*image, steps, gray, output (*image, { method }));
      check_scan (reduced, view_steps, gray, output (reduced, { method }));
      check_scan (reduced, steps, gray,
                  output (reduced, { method }, exporting));
    }

  const auto fast
      = output (odd, { dither_method::fs1_rgb },
                { .region = odd.bounds (), .quality = render_quality::proxy });
  // red codes from the paired loop at 568e41788a:src/iop/dither.c:490
  constexpr std::string_view paired_rows[]{ "01010", "00101", "10101", "01011",
                                            "01010", "01011", "01010" };
  const auto odd_bounds = odd.bounds ();
  for (int j = 0; j < odd_bounds.height; ++j)
    for (int i = 0; i < odd_bounds.width; ++i)
      if (fast (odd_bounds.x + i, odd_bounds.y + j, 0)
          != float (paired_rows[j][i] - '0'))
        return 5;

  for (const auto purpose :
       { render_purpose::thumbnail, render_purpose::export_file })
    _compare (output (odd, { dither_method::fs1_rgb },
                      { .region = odd.bounds (),
                        .purpose = purpose,
                        .quality = render_quality::proxy }),
              _diffusion (odd, 1, false));

  const auto auto_ = dither_settings{};
  _compare (output (odd, auto_), odd);
  _compare (output (odd, auto_,
                    { .region = odd.bounds (),
                      .purpose = render_purpose::thumbnail,
                      .depth = precision::u8 }),
            odd);
  for (const auto depth : { precision::u8, precision::u10, precision::u12,
                            precision::u16, precision::f16, precision::f32 })
    {
      exporting.depth = depth;
      const auto actual = output (odd, auto_, exporting);
      if (floating_point (depth))
        _compare (actual, odd);
      else
        check_scan (odd, (1 << sample_bits (depth)) - 1, false, actual);
    }
  exporting.depth = precision::u8;
  exporting.format = { color_model::cmyk, channel_role::ink };
  _compare (output (odd, auto_, exporting), odd);
  _compare (cases::apply (
                operation_values{ dither_settings{ dither_method::fs2_gray } },
                odd, device, memory_budget (1 << 20))
                .pixels,
            _diffusion (odd, 3, true));

  auto bands = _gradient (5, 1);
  const auto b = bands.bounds ();
  constexpr float levels[]{ -.8f, 0.f, .5f, 1.f, 1.8f };
  for (int x = 0; x < b.width; ++x)
    for (int c = 0; c < 3; ++c)
      bands (b.x + x, b.y, c) = levels[x];
  for (int steps = 1; steps <= 7; ++steps)
    {
      const auto p = dither_settings{ dither_method (
          int (dither_method::posterize2) + steps - 1) };
      const auto actual = output (bands, p);
      for (int x = 0; x < b.width; ++x)
        for (int c = 0; c < 4; ++c)
          {
            const float expected = c == 3 ? bands (b.x + x, b.y, c)
                                          : _nearest (levels[x], steps);
            const float tolerance
                = c == 3 ? 0.f
                         : std::numeric_limits<float>::epsilon ()
                               * std::max (1.f, std::abs (expected));
            if (std::abs (actual (b.x + x, b.y, c) - expected) > tolerance)
              throw std::runtime_error ("posterize steps "
                                        + std::to_string (steps) + ", sample "
                                        + std::to_string (levels[x]));
          }
    }

  constexpr auto random = dither_settings{ dither_method::random, -13.625f };
  const auto noisy = output (odd, random);
  // first row reference triangular noise at pixel-index seeds 0 through 4.
  constexpr float noise[]{ .8184752f, .10088271f, -.8208507f, -.8875727f,
                           -.3939253f };
  const auto rect = odd.bounds ();
  for (int x = 0; x < rect.width; ++x)
    for (int c = 0; c < 4; ++c)
      {
        const auto sample = odd (rect.x + x, rect.y, c);
        const auto expected
            = c == 3 ? sample
                     : std::clamp (
                           sample + std::exp2 (random.damping / 10) * noise[x],
                           0.f, 1.f);
        if (std::abs (noisy (rect.x + x, rect.y, c) - expected) > 1.e-7f)
          return 2;
      }
  const pixel_rect window{ -2, 12, 2, 3 };
  _compare (output (odd.crop (window), random, {}, odd.bounds ()),
            noisy.crop (window));
  _compare (output (odd, random), noisy);

  const auto &spec = operation (dither_settings::name);
  if (spec.version () != 1 || defaults (spec.name) != operation_values (auto_)
      || spec.presets.size () != 1
      || spec.presets.front ().fields
             != operation_values (
                    dither_settings{ dither_method::automatic, -200 })
                    .fields
      || valid_operation (dither_settings{ dither_method (18) })
      || valid_operation (dither_settings{ dither_method::random, -201 })
      || valid_operation (dither_settings{
          dither_method::random, std::numeric_limits<float>::quiet_NaN () }))
    return 3;
  for (int method = 0; method <= int (dither_method::posterize8); ++method)
    {
      const operation_values settings
          = dither_settings{ dither_method (method), random.damping };
      edit image{};
      image.stack = { { instance_id{ 3 }, settings } };
      if (*decode_edit (encode_edit (cases::valid (image))) != image)
        return 4;
    }
}
