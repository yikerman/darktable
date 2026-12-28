/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/channelmixerrgb/checker.h"
#include "ops/colormapping/settings.h"
#include "ops/crop/settings.h"
#include "ops/flip/settings.h"
#include "runtime/dispatch.h"
#include "tests/unit/COLOR_BOUNDARY/check.h"
#include "tests/unit/support/edits.h"

using namespace dt;
using namespace dt::ops;
using namespace dt::ops::calibration;
using cases::check;
using cases::close;

namespace
{
constexpr instance_id target{ 3 };
constexpr pixel_rect area{ 0, 0, 192, 128 };

struct scene
{
  pinned_source file{ std::array<std::uint8_t, 1>{ 7 } };
  revision_resources resources{};
  edit image{};
  image_buffer rgb = image_buffer::allocate (
      area, { color_model::rgb, channel_role::alpha });
  decoded_image input{ file.id (),
                       { .decoder = image_decoder::tiff,
                         .full = area,
                         .active = area,
                         .working = image.working },
                       rgb };

  scene ()
  {
    resources.originals.emplace (file.id (), file);
    image.source = file.id ();
    for (int y = 0; y < area.height; ++y)
      for (int x = 0; x < area.width; ++x)
        {
          rgb (x, y, 0) = x < 96 ? .125f : .375f;
          rgb (x, y, 1) = y < 64 ? .5f : .625f;
          rgb (x, y, 2) = .25f;
          rgb (x, y, 3) = 1;
        }
  }

  request_ptr
  request (sample_grid grid = {}) const
  {
    render_options options{ .region = {}, .grid = grid, .through = target };
    options.region = photo_bounds (image, input, options);
    return capture_request (cases::valid (image), resources, options);
  }
};

void
_chart (backend device)
{
  scene s;
  channelmixerrgb_settings swap{ .illuminant = scene_illuminant::pipeline,
                                 .adaptation = calibration_space::rgb,
                                 .red = { 0, 1, 0 },
                                 .green = { 1, 0, 0 } };
  s.image.stack = { { { 1 }, flip_settings{ orientation::right } },
                    { { 2 }, crop_settings{ .125f, .125f, .875f, .875f } },
                    { .id = target, .params = swap, .opacity = 0 } };
  const auto request = s.request ({ .5 });
  check (request->options.region.width == 48
         && request->options.region.height == 72);
  for (bool whole : { false, true })
    {
      const memory_budget budget (32 << 20);
      tile_stats stats;
      for (bool validate : { false, true })
        {
          const auto result = analyze_tiled (
              request, s.input, checker_analysis ({ .validate = validate }),
              budget, { 16, 16, whole, &stats, device });
          check (stats.whole_frame == whole
                 && stats.tiles == (whole ? 1u : 15u));
          const auto &reading = result.as<checker_reading> ();
          check (reading.request.validate == validate
                 && reading.working == s.image.working);
          check (reading.sums.size () == 24
                 && budget.used () == 24 * 4 * sizeof (float));
          for (int i = 0; i < 24; ++i)
            {
              const auto &v = reading.sums.at (i);
              check (v[3] > 0);
              // after a clockwise turn, upper left reads the lower left of the
              // source
              close (v[validate ? 1 : 0] / v[3], i < 12 ? .125 : .375, .001);
              close (v[validate ? 0 : 1] / v[3], i % 6 < 3 ? .625 : .5, .001);
              close (v[2] / v[3], .25, .001);
            }
        }
      check (!budget.used ());
    }
  render_dispatch engine ({ .device = device, .edge = 16 });
  int attempts = 0;
  tile_stats replay;
  const auto retry = engine.analyze (
      request, s.input,
      [&] (device_chain &chain, const image_buffer &, const bound_operation &,
           const operation_context &, const memory_budget &, std::stop_token)
        {
          if (++attempts == 1)
            throw device_chain::failure{ halide_error_code_out_of_memory };
          return typed_settings (chain.target () == backend::cpu);
        },
      {}, &replay);
  check (retry.as<bool> () && attempts == 2
         && replay.retry_code == halide_error_code_out_of_memory);
}

void
_camera ()
{
  scene s;
  auto &facts = s.input.facts;
  facts.decoder = image_decoder::linear_raw;
  facts.xyz_to_camera = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
  facts.as_shot_neutral = { .85f, 1, .7f };
  facts.white = 1;
  auto root = initial_edit (s.input);
  const auto id = cases::step<channelmixerrgb_settings> (*root).id;
  const auto request = capture_request (
      root, s.resources, { .region = area, .readings = { id } });
  render_dispatch engine ({ .edge = 32 });
  for (bool warm : { false, true })
    {
      render_stats stats;
      const auto result = engine.render (request, s.input, {}, &stats);
      check (stats.reused == warm);
      const auto &light = result.readings.at (id).as<std::optional<triple>> ();
      check (light.has_value ());
      for (int i = 0; i < 3; ++i)
        close ((*light)[i], (*facts.as_shot_neutral)[i], .0002);
    }
}

void
_palette ()
{
  scene s;
  s.image.stack = { { target, colormapping_settings{}, false } };
  for (int y = 0; y < area.height; ++y)
    for (int x = 0; x < area.width; ++x)
      for (int c = 0; c < 3; ++c)
        s.rgb (x, y, c) = x < 96 ? .125f : 1.f;
  const auto reduce
      = [] (device_chain &, const image_buffer &lab, const bound_operation &,
            const operation_context &context, const memory_budget &budget,
            std::stop_token stop)
    {
      check (lab.bounds () == area && lab.grid () == sample_grid{}
             && context.frame.native == area);
      check (lab.format ().model == color_model::lab);
      // L* of neutral 1/8 is 116 * cbrt(1/8) - 16
      close (lab (0, 0, 0), 42, .0001);
      close (lab (191, 127, 0), 100, .0001);
      check (budget.used () == area.width * area.height * 16);
      check (!stop.stop_requested ());
      return typed_settings (lab (0, 0, 0));
    };
  const auto request = s.request ();
  constexpr auto bytes = area.width * area.height * 16;
  render_dispatch engine (
      { .edge = 32, .work_bytes = bytes + bytes / 2, .cache_bytes = 0 });
  tile_stats stats;
  const auto result = engine.analyze (request, s.input, reduce, {}, &stats);
  close (result.as<float> (), 42, .0001);
  check (stats.tiles > 1 && !engine.used () && engine.peak () < 2 * bytes);
  auto clipped = request->options;
  --clipped.region.width;
  check (cases::refuses (
      [&]
        {
          engine.analyze (
              capture_request (cases::valid (s.image), s.resources, clipped),
              s.input, reduce);
        }));
  render_dispatch small ({ .work_bytes = bytes - 1 });
  try
    {
      small.analyze (request, s.input, reduce);
      check (false);
    }
  catch (const std::bad_alloc &)
    {
      check (!small.used ());
    }
  std::stop_source stop;
  stop.request_stop ();
  try
    {
      engine.analyze (request, s.input, reduce, stop.get_token ());
      check (false);
    }
  catch (const job_canceled &)
    {
      check (!engine.used ());
    }
}
}

int
main (int argc, char **argv)
{
  _chart (argc == 1                                ? backend::cpu
          : std::string_view (argv[1]) == "opencl" ? backend::opencl
                                                   : backend::vulkan);
  _camera ();
  _palette ();
}
