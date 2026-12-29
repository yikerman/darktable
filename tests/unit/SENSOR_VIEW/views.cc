/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/input.h"
#include "ops/borders/settings.h"
#include "ops/crop/settings.h"
#include "ops/demosaic/settings.h"
#include "ops/exposure/settings.h"
#include "ops/highlights/settings.h"
#include "ops/lens/settings.h"
#include "runtime/dispatch.h"
#include "runtime/frame_output.h"
#include "tests/unit/OP_crop/labels.h"
#include "tests/unit/OP_demosaic/fixtures.h"
#include "tests/unit/support/profile.h"
#include "tests/unit/support/render.h"

#include <cmath>
#include <print>

using namespace dt;
using namespace dt::ops;
using cases::check;

namespace
{
constexpr instance_id high{ 2 };
constexpr pixel_rect sensor{ 5, 3, 160, 148 }, turned{ 0, 0, 148, 160 };

request_ptr
_request (const pinned_source &source, const edit &image,
          render_options options)
{
  revision_resources resources;
  resources.originals.emplace (source.id (), source);
  return capture_request (cases::valid (image), resources,
                          std::move (options));
}

render_options
_view (const edit &image, pixel_rect region, highlight_mask mask)
{
  return { .region = region,
           .view
           = view_of<highlights_settings> (high, highlights_view{ mask }),
           .display = display_targets{ bind_target (image.output),
                                       bind_proof (image.output) },
           .readings = { high } };
}

evaluated_image
_render (const request_ptr &request, const decoded_image &original,
         backend device)
{
  tile_stats stats;
  auto result = evaluate_tiled (request, original, memory_budget (64 << 20),
                                { 59, 43, false, &stats, device });
  check (!stats.retry_code && !stats.whole_frame && stats.tiles > 1);
  if (device != backend::cpu)
    check (stats.device_tiles == stats.tiles && stats.submitted
           && stats.uploaded && stats.downloaded);
  std::println ("device {} tiles {} device tiles {} submitted {} uploaded {} "
                "downloaded {} maximum input {}",
                int (device), stats.tiles, stats.device_tiles, stats.submitted,
                stats.uploaded, stats.downloaded, stats.max_input_pixels);
  return result;
}

image_buffer
_show (const request_ptr &request, const decoded_image &original,
       backend device)
{
  const auto result = _render (request, original, device);
  const auto frame = make_frame (*request, result);
  check (frame.mask_displayed && frame.monitor_codes && !result.plane
         && !result.readings.contains (high));
  return encode_frame (frame);
}

void
_mosaic (input_kind kind, backend device)
{
  const pinned_source source (std::array<std::uint8_t, 1>{ 5 });
  const bool fuji = kind == input_kind::xtrans;
  const bool four = kind == input_kind::four_color;
  input_facts facts{ .decoder
                     = fuji ? image_decoder::xtrans : image_decoder::bayer,
                     .full = sensor,
                     .active = sensor,
                     .exif_orientation = 6,
                     .cfa = { { 0, 1, 1, 2 } },
                     .white = 1 };
  if (fuji)
    facts.xtrans = cases::fuji;
  if (four)
    {
      facts.cfa = { { 0, 1, 3, 2 } };
      facts.fourth = fourth_channel{ { .25f, .5f, .25f }, 1 };
    }
  const auto site = [&] (int x, int y)
    { return fuji ? cases::fuji[6 * (y % 6) + x % 6] : facts.cfa.at (x, y); };
  auto raw = image_buffer::allocate (
      sensor, { color_model::none, channel_role::sensor });
  for (int y = sensor.y; y < sensor.y + sensor.height; ++y)
    for (int x = sensor.x; x < sensor.x + sensor.width; ++x)
      raw (x, y) = (x == 82 && y == 80) || (x > 100 && y > 90)
                       ? 1.125f
                       : .025f * (1 + site (x, y) + (x + 3 * y) % 11);
  raw (80, 80) = .987f;
  raw (81, 80) = .986f;
  raw (83, 80) = 1;
  decoded_image original{ source.id (), facts, raw };
  auto method = default_demosaic (kind);
  if (!four)
    {
      method.method
          = fuji ? reconstruction::markesteijn_dual : reconstruction::rcd_dual;
      if (!fuji)
        method.greens = green_match::both;
    }
  edit image{};
  image.source = source.id ();
  image.input = facts.traits ();
  image.working = DT_COLORSPACE_LIN_REC709;
  image.color.profile = four ? DT_COLORSPACE_NONE : DT_COLORSPACE_LIN_REC2020;
  image.stack
      = { { { 1 }, rawprepare_settings{ cases::unbalanced } },
          { high, highlights_settings{ .mode = highlight_method::opposed } },
          { { 3 }, method },
          { { 4 }, exposure_settings{ 1 } } };
  image.stack[1].coverage = mask_id{ 6 };
  image.stack[1].opacity = 0;
  image.masks[{ 6 }] = { high, ellipse{ { .5f, .5f }, .2f, .2f } };
  image.stack.back ().coverage = mask_id{ 7 };
  image.masks[{ 7 }] = { { 4 }, ellipse{ { .5f, .5f }, .3f, .3f } };

  // pin 568e41788a demosaicing/rcd.c:65-94 averages each filter separately
  // before the quarter turn. a missing color at an edge contributes zero
  const auto expect = [&] (highlight_mask mask, auto value, float gain = 1)
    {
      const auto options = _view (image, turned, mask);
      const auto request = _request (source, image, options);
      const auto codes = _show (request, original, device);
      const auto plan = cases::plan (request, original);
      check (plan.stages.back ().steps[1].needs_everything ()
             == (mask != highlight_mask::clipped));
      for (int y = 0; y < turned.height; ++y)
        for (int x = 0; x < turned.width; ++x)
          {
            const int u = sensor.x + y, v = sensor.y + sensor.height - 1 - x;
            std::array<float, 4> sum{};
            std::array<int, 4> count{};
            for (int j = std::max (sensor.y, v - 1);
                 j <= std::min (sensor.y + sensor.height - 1, v + 1); ++j)
              for (int i = std::max (sensor.x, u - 1);
                   i <= std::min (sensor.x + sensor.width - 1, u + 1); ++i)
                {
                  const auto c = site (i, j);
                  sum[c] += std::max (0.f, value (i, j));
                  ++count[c];
                }
            for (int c = 0; c < 3; ++c)
              check (std::abs (codes (x, y, c)
                               - gain * sum[c] / std::max (1, count[c]))
                     < 2e-6f);
            check (codes (x, y, 3) == 1);
          }
      return codes;
    };
  const auto indicator = [&] (int x, int y)
    { return raw (x, y) < (four ? 1.f : .987f) ? .2f * raw (x, y) : 1.f; };
  const auto plain = expect (highlight_mask::clipped, indicator);
  if (four)
    return;
  image.color.profile = DT_COLORSPACE_LIN_REC709;
  image.stack.back ().params = exposure_settings{ -1 };
  image.stack[2].params = default_demosaic (kind);
  original.facts.post_gain = std::make_shared<const gain_map> (
      2, 2, 1, 0.f, 0.f, 1.f, 1.f, std::vector<float> (4, 1.25f));
  expect (highlight_mask::clipped, indicator, 1.25f);
  original.facts.post_gain.reset ();

  method.sharpen = true;
  method.iterations = 1;
  method.radius = 0;
  image.stack[2].params = method;
  const auto request = _request (
      source, image, _view (image, turned, highlight_mask::clipped));
  const auto sharp = _show (request, original, device);
  const auto whole = evaluate_photo (request, original);
  float change = 0;
  for (int y = 0; y < turned.height; ++y)
    for (int x = 0; x < turned.width; ++x)
      {
        change = std::max (change, std::abs (sharp (x, y) - plain (x, y)));
        check (std::abs (sharp (x, y) - whole.pixels (x, y)) < 2e-5f);
      }
  check (change > 1e-4f);

  const highlights_settings segments{ .mode = highlight_method::segments,
                                      .recovery = rebuild::generic,
                                      .strength = .7f };
  image.stack[1].params = segments;
  image.stack[2].params = default_demosaic (kind);
  for (const auto mask :
       { highlight_mask::combine, highlight_mask::candidating,
         highlight_mask::strength })
    {
      const typed_settings view (highlights_view{ mask });
      auto context = cases::context_of (raw);
      context.frame.facts = &facts;
      context.view = &view;
      const auto sites
          = run_operation (raw, present (bind_operation (segments)), context,
                           backend::cpu, memory_budget (64 << 20))
                .pixels;
      expect (mask, [&] (int x, int y) { return sites (x, y); });
    }
}

void
_rgb (backend device)
{
  constexpr pixel_rect area{ 0, 0, 160, 144 };
  const pinned_source source (std::array<std::uint8_t, 1>{ 9 });
  auto pixels = image_buffer::allocate (
      area, { color_model::rgb, channel_role::alpha });
  for (int y = 0; y < area.height; ++y)
    for (int x = 0; x < area.width; ++x)
      {
        pixels (x, y, 0) = x / 256.f;
        pixels (x, y, 1) = .5f;
        pixels (x, y, 2) = 1;
        pixels (x, y, 3) = .75f;
      }
  auto original = cases::rgb_original (source.id (), pixels);
  original.facts.decoder = image_decoder::jpeg;
  edit image{};
  image.source = source.id ();
  image.stack = { { high, highlights_settings{ .clip = .5f } },
                  { { 3 }, crop_settings{ .left = .25f } },
                  { { 4 }, borders_settings{ .size = .1f } } };
  const auto canvas = photo_bounds (image, original);
  const auto options = _view (image, canvas, highlight_mask::clipped);
  const auto shown = _request (source, image, options);
  const auto codes = _show (shown, original, device);
  const int left = (canvas.width - 120) / 2;
  for (int x = 0; x < 120; ++x)
    {
      const auto v = pixels (x + 40, 64, 0);
      check (codes (x + left, 64, 0) == (v < .5f ? .2f * v : 1.f));
      check (codes (x + left, 64, 1) == 1 && codes (x + left, 64, 2) == 1);
    }
  check (codes (0, 0, 0) == 1);
  auto normal = options;
  normal.view.reset ();
  const auto photo = _request (source, image, normal);
  const auto hidden = make_cache_key (*photo, original);
  const auto visible = make_cache_key (*shown, original);
  render_cache cache (memory_budget (16 << 20));
  check (visible != hidden
         && cache.publish (visible, evaluate_photo (shown, original)));
  check (!cache.reuse (hidden, *photo));
  const auto restored = evaluate_photo (photo, original);
  check (!make_frame (*photo, restored).mask_displayed);
  check (cache.publish (hidden, restored));
  check (cache.reuse (visible, *shown)->pixels (left, 64) == codes (left, 64));
  auto invalid = options;
  invalid.display.reset ();
  invalid.purpose = render_purpose::export_file;
  check (cases::rejects ([&] { _request (source, image, invalid); }));
  invalid.view.reset ();
  const auto exported = _request (source, image, invalid);
  const auto delivery
      = delivery_channels (*exported, evaluate_photo (exported, original));
  for (int c = 0; c < 3; ++c)
    check (std::lround (255 * delivery (left + 110, 64, c)) == 188);

  // upstream exposure changes the samples and the sensor saturation metadata.
  // the RGB threshold still acts at exactly half a unit
  image.stack.insert (image.stack.begin (), { { 1 }, exposure_settings{ 1 } });
  const auto brighter
      = _show (_request (source, image, options), original, device);
  check (brighter (left + 23, 64) == .2f * (63 / 128.f));
  check (brighter (left + 24, 64) == 1);
}

void
_lens (backend device)
{
  cases::labels photo (160, 144);
  photo.image.facts.decoder = image_decoder::jpeg;
  auto &pixels = std::get<image_buffer> (photo.image.pixels);
  for (int y = 0; y < 144; ++y)
    for (int x = 0; x < 160; ++x)
      for (int c = 0; c < 3; ++c)
        pixels (x, y, c) = .25f;
  const lens_settings lens{ .method = lens_method::manual,
                            .v_strength = .6f,
                            .v_radius = 0,
                            .v_steepness = .75f };
  auto image = photo.photo (
      { { high, highlights_settings{ .clip = .5f } }, { { 3 }, lens } });
  const auto options = _view (image, {}, highlight_mask::clipped);
  const auto show = [&]
    { return _show (photo.request (image, options), photo.image, device); };
  // a corner gains 1 + 2 * .6 * .75 before the eye, never after it
  const auto codes = show ();
  check (codes (0, 0) == .05f && codes (80, 72) == .05f);
  auto normal = options;
  normal.view.reset ();
  const auto restored
      = _render (photo.request (image, normal), photo.image, device);
  check (std::abs (restored.pixels (0, 0) - .475f) < 1e-6f
         && restored.pixels (80, 72) == .25f);
  const auto file = photo.request (
      image, { .region = {}, .purpose = render_purpose::export_file });
  const auto delivery
      = delivery_channels (*file, _render (file, photo.image, device));
  check (std::lround (255 * delivery (0, 0)) == 183);
  std::swap (image.stack.front (), image.stack.back ());
  check (std::abs (show () (0, 0) - .095f) < 1e-6f);
}

void
_resize_cache (backend device)
{
  // every label clips to white. at half size the black frame occupies five
  // columns if drawn after resizing, or nine native columns sampled at x=8.5
  const cases::labels photo (160, 144);
  const borders_settings black{ .size = .1f, .color = {} };
  for (const bool twice : { false, true })
    {
      auto image = photo.photo ({ { high, highlights_settings{ .clip = .5f } },
                                  { { 3 }, black },
                                  { { 4 }, exposure_settings{ 1 } } });
      if (twice)
        image.stack.push_back ({ { 5 }, black });
      const auto request = [&] (bool exposure, double scale)
        {
          image.stack[2].enabled = exposure;
          auto options = _view (image, {}, highlight_mask::clipped);
          options.grid.scale = scale;
          return photo.request (image, options);
        };
      const auto key = [&] (const request_ptr &r)
        {
          return make_cache_key (*r, photo.image, cache_stage::working,
                                 device);
        };
      const auto native = request (false, 1);
      check (key (native) == key (request (true, 1)));
      const auto a = request (false, .5), b = request (true, .5);
      check (a->options.region == b->options.region);
      const auto before = _render (a, photo.image, device);
      const auto after = _render (b, photo.image, device);
      const int x = twice ? 9 : 4;
      check (before.pixels (x, 40) == 0
             && std::abs (after.pixels (x, 40) - .5f) < 1e-6f);

      render_cache cache (memory_budget (4 << 20));
      check (cache.publish (key (a), before));
      check (!cache.reuse (key (b), *b));
      check (cache.publish (key (b), after));
      const auto hit_a = cache.reuse (key (a), *a);
      const auto hit_b = cache.reuse (key (b), *b);
      check (hit_a && cases::same (hit_a->pixels, before.pixels, 0));
      check (hit_b && cases::same (hit_b->pixels, after.pixels, 0));

      image.output.type = DT_COLORSPACE_LIN_REC709;
      image.stack[2].params = exposure_settings{ -1 };
      check (key (a) == key (request (false, .5)));
      check (key (b) == key (request (true, .5)));
    }
}

void
_camera (const char *filename)
{
  const auto source = present (pinned_source::read (filename));
  const auto original = decode_source (source);
  const auto image = initial_edit (original);
  const auto bounds = photo_bounds (*image, original);
  const auto id = cases::step<highlights_settings> (*image).id;
  render_options options{ .region
                          = { bounds.width / 2, bounds.height / 2, 64, 48 },
                          .view = view_of<highlights_settings> (
                              id, highlights_view{ highlight_mask::clipped }),
                          .display
                          = display_targets{ bind_target (image->output) } };
  for (const double scale : { 1., .125 })
    {
      options.grid.scale = scale;
      if (scale < 1)
        options.region = photo_bounds (*image, original, options);
      const auto request = _request (source, *image, options);
      memory_budget budget (execution_options{}.work_bytes);
      tile_stats stats;
      const auto result
          = evaluate_tiled (request, original, budget, { .stats = &stats });
      check (!stats.whole_frame
             && stats.max_input_pixels
                    < std::size_t (bounds.width) * bounds.height);
      check (make_frame (*request, result).mask_displayed);
      std::println ("{} by {} scale {} charge {} tiles {} largest input {}",
                    options.region.width, options.region.height, scale,
                    budget.peak (), stats.tiles, stats.max_input_pixels);
    }
}
}

int
main (int argc, char **argv)
{
  cases::profile profile;
  if (argc == 3)
    {
      _camera (argv[2]);
      return 0;
    }
  const auto device = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  for (auto kind :
       { input_kind::bayer, input_kind::xtrans, input_kind::four_color })
    _mosaic (kind, device);
  _rgb (device);
  _lens (device);
  _resize_cache (device);
}
