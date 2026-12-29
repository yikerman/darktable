/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/decoders/raw.h"
#include "codecs/encoders/dng.h"
#include "ir/edit_codec.h"
#include "ops/crop/settings.h"
#include "ops/highlights/settings.h"
#include "ops/overlay/settings.h"
#include "ops/profile_gamma/settings.h"
#include "ops/rasterfile/settings.h"
#include "ops/toneequal/settings.h"
#include "ops/velvia/settings.h"
#include "runtime/cache.h"
#include "runtime/frame_output.h"
#include "runtime/tiles.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include "tests/unit/support/render.h"

#include <cmath>
#include <fcntl.h>
#include <format>
#include <source_location>
#include <unistd.h>

namespace dt
{
extern const decoder rawspeed_decoder;
}

namespace
{
using namespace dt;
using namespace dt::ops;
using enum highlight_method;
constexpr pixel_rect area{ 0, 0, 77, 83 }, hit{ 37, 40, 1, 1 };
constexpr sensor_levels gains{ 2, 1, 1.5f, 1 };
constexpr mask_id plane{ 1 };

void
_check (bool ok, std::source_location at = std::source_location::current ())
{
  if (!ok)
    throw std::runtime_error (
        std::format ("linear RAW failed at {}", at.line ()));
}

void
_close (double actual, double expected,
        std::source_location at = std::source_location::current ())
{
  if (!(std::abs (actual - expected) < 2e-4))
    throw std::runtime_error (
        std::format ("line {}: {} != {}", at.line (), actual, expected));
}

double
_green (int neighbors)
{
  // 568e41788a src/iop/hlreconstruct/opposed.c:178-195,230-232
  // only the green samples at .5 count. their opposing channels are both .375
  const auto estimate = std::pow ((std::cbrt (1.75) + std::cbrt (.75)) / 2, 3);
  return estimate + (neighbors > 30 ? .125 : 0.);
}

pinned_source
_fixture (const cases::profile &paths, int neighbors)
{
  // EXIF 6. the matrix describes R_camera = (R - .2 G) / .8 before gains
  constexpr pixel_rect frame{ 0, 0, area.height, area.width };
  const input_facts f{ .decoder = image_decoder::linear_raw,
                       .full = frame,
                       .active = frame,
                       .exif_orientation = 6,
                       .make = "test",
                       .model = "linear",
                       .white = 4096,
                       .as_shot_neutral = std::array{ .5f, 1.f, 2.f / 3 },
                       .xyz_to_camera = std::array{
                           (3.24097f + .2f * .96924f) / 1.6f,
                           (-1.53738f - .2f * 1.87597f) / 1.6f,
                           (-.49861f - .2f * .04156f) / 1.6f, -.96924f,
                           1.87597f, .04156f, .05563f / 1.5f, -.20398f / 1.5f,
                           1.05697f / 1.5f } };
  auto codes = sample_buffer<std::uint16_t>::allocate (
      frame, { color_model::rgb, channel_role::padding });
  for (int y = 0; y < area.height; ++y)
    for (int x = 0; x < area.width; ++x)
      {
        const bool bright = (x == hit.x && y == hit.y) || (x == 76 && y == 82);
        const bool near = x >= 30 && x < 36 && y >= 33 && y < 39
                          && 6 * (y - 33) + x - 30 < neighbors;
        const int v = area.width - 1 - x;
        codes (y, v, 0) = bright ? 3584 : 768;
        codes (y, v, 1) = bright ? 4064 : near ? 2048 : 512;
        codes (y, v, 2) = bright ? 2048 : 1024;
        codes (y, v, 3) = 0;
      }
  const auto path = paths.output / "linear.dng";
  const int fd = open (path.c_str (), O_CREAT | O_TRUNC | O_RDWR, 0600);
  _check (fd >= 0);
  write_dng (fd, f, codes);
  _check (close (fd) == 0);
  return present (pinned_source::read (path));
}

edit
_stack (const decoded_image &original)
{
  _check (original.facts.kind () == input_kind::linear_raw);
  auto image = *initial_edit (original);
  image.working = DT_COLORSPACE_LIN_REC709;
  image.stack.resize (2);
  _check (image.stack.back ().enabled
          && image.stack.back ().params.as<highlights_settings> ().mode
                 == opposed);
  image.stack.front ().params = rawprepare_settings{ gains };
  _check (photo_bounds (image, original) == area);
  return image;
}

void
_order (const pinned_source &source, const pinned_source &other_source)
{
  const auto original = decode_source (source);
  auto image = _stack (original);
  revision_resources resources;
  resources.originals.emplace (source.id (), source);
  const auto high = image.stack.back ().id, sensor = image.stack.front ().id;
  const auto prefix = [&] (edit root)
    {
      root.masks[plane]
          = { sensor, threshold{ guide::candidate, channel::red, .35f } };
      return capture_request (
          cases::valid (root), resources,
          { .region = area, .through = sensor, .plane = plane });
    };
  const auto native = prefix (image);
  auto bare = image;
  bare.stack.pop_back ();
  const auto converted = prefix (bare);
  // dark background has red .375 in the camera and .325 in working RGB
  _check ((*evaluate_photo (native, original).plane) (8, 8) == 1);
  _check ((*evaluate_photo (converted, original).plane) (8, 8) == 0);
  _check (make_cache_key (*native, original)
          != make_cache_key (*converted, original));

  constexpr instance_id layer{ 20 }, transfer{ 21 }, file{ 22 };
  image = *checked (insert_default (image, { file, rasterfile_settings{} }));
  image = *checked (
      insert_default (image, { transfer, profile_gamma_settings{} }));
  const auto request = [&] (render_options options)
    {
      options.region = photo_bounds (image, original, options);
      return capture_request (cases::valid (image), resources, options);
    };
  const auto early
      = render_options{ .region = {},
                        .grid = { .5 },
                        .purpose = render_purpose::export_file,
                        .filters = { .scaling = pixel_filter::bilinear },
                        .resize_early = true };
  _check (first_rgb (image) == 1 && resize_start (image, early) == 3
          && cases::valid (image).working_start () == 4);
  const auto stage = cases::plan (request (early), original).stages.back ();
  _check (stage.steps[2].frame.scale == 1 && stage.steps[3].frame.scale == .5);
  const auto log = [] (double v) { return .5 + .1 * std::log2 (v / .18); };
  const auto out = evaluate_photo (request ({}), original);
  _close (out.pixels (8, 8), .8 * log (.375) + .2 * log (.125));
  // the half-size bilinear footprint samples the repaired site with weight
  // (3/8)^2 before applying the logarithmic transfer
  constexpr double w = 9. / 64;
  const auto reduced = evaluate_photo (request (early), original);
  _close (reduced.pixels (18, 20),
          .8 * log (std::lerp (.375, 1.75, w))
              + .2 * log (std::lerp (.125, _green (31), w)));
  const revision_id other{ 10 };
  bare.source = other_source.id ();
  resources.originals.emplace (other_source.id (), other_source);
  resources.revisions.emplace (other, cases::valid (bare));
  image = *checked (insert_instance (
      image, { layer, overlay_settings{ { other, sensor } } }, high));
  _check (cases::valid (image).working_start () == 2
          && resize_start (image, early) == 2);
  _close (evaluate_photo (request ({}), original).pixels (8, 8), log (.325));
  image.stack[2].enabled = false;
  _check (cases::valid (image).working_start () == 5
          && resize_start (image, early) == 4);
  image.stack.pop_back ();
  _check (cases::valid (image).working_start () == 4);
  image.stack[2] = { layer, velvia_settings{ .strength = 0 } };
  _check (cases::valid (image).working_start () == 2);
}

void
_views (const pinned_source &source)
{
  const auto original = decode_source (source);
  auto image = _stack (original);
  image.color.profile = DT_COLORSPACE_SRGB;
  const auto high = image.stack.back ().id;
  constexpr instance_id tone{ 11 };
  image.stack.push_back (
      { tone, toneequal_settings{ .method = toneequal_method::value,
                                  .details = toneequal_filter::none } });
  image.stack.push_back ({ { 12 }, crop_settings{ .left = .25f } });
  image.stack.push_back ({ { 13 }, profile_gamma_settings{} });
  const auto root = cases::valid (image);
  _check (root.working_start () == image.stack.size ());
  revision_resources resources;
  resources.originals.emplace (source.id (), source);
  render_options options{ .region = photo_bounds (image, original),
                          .display
                          = display_targets{ bind_target (image.output),
                                             bind_proof (image.output) } };
  const auto request
      = [&] { return capture_request (root, resources, options); };
  const auto proof = request ();
  const auto exported = capture_request (
      root, resources,
      { .region = options.region, .purpose = render_purpose::export_file });
  options.view = view_of<highlights_settings> (
      high, highlights_view{ highlight_mask::clipped });
  _check (options.view->monitor_codes);
  const auto diagnostic = request ();
  _check (make_cache_key (*diagnostic, original)
          != make_cache_key (*proof, original));
  _check (make_cache_key (*diagnostic, original)
          != make_cache_key (*exported, original));
  const auto marked
      = make_frame (*diagnostic, evaluate_photo (diagnostic, original));
  const auto normal = evaluate_photo (proof, original);
  _check (marked.mask_displayed
          && !make_frame (*proof, normal).mask_displayed);
  _close (evaluate_photo (exported, original).pixels (hit.x - 19, hit.y),
          normal.pixels (hit.x - 19, hit.y));
  _close ((*marked.monitor_codes) (hit.x - 19, hit.y), .35);
  options.view = view_of<toneequal_settings> (tone, toneequal_view{ true });
  // monitor codes already express the tone mask, even with an input
  // transfer pending. camera maximum .375 gives sqrt((.375*256-1)/255)
  _close (evaluate_photo (request (), original).pixels (8, 8),
          std::sqrt (95. / 255));
}

void
_memory ()
{
  // a one-column crop still has one cell across in both 3x3 masks
  constexpr pixel_rect r{ 0, 0, 1, 192 };
  const input_facts f{ .decoder = image_decoder::linear_raw,
                       .full = r,
                       .active = r };
  const auto op
      = present (bind_operation (highlights_settings{ .mode = opposed }));
  const operation_frame frame{ tag<space::input> (r), 1, &f };
  _check (op.scratch (192, frame) >= 2 * 64 * sizeof (std::int32_t));
}

void
_reconstruct (const pinned_source &source, const decoded_image &original,
              int neighbors, backend device)
{
  auto image = _stack (original);
  const auto high = image.stack.back ().id;
  revision_resources resources;
  resources.originals.emplace (source.id (), source);
  const auto render = [&] (render_options options)
    {
      const auto root = decode_edit (encode_edit (cases::valid (image)));
      _check (*root == image);
      const auto request = capture_request (root, resources, options);
      tile_stats stats{};
      const auto result
          = evaluate_tiled (request, original, memory_budget (64 << 20),
                            { 17, 19, false, &stats, device });
      _check (!stats.retry_code
              && (device == backend::cpu || stats.device_tiles));
      if (image.stack.back ().params.as<highlights_settings> ().mode == clip)
        _check (stats.tiles > 1);
      return result;
    };
  image.masks[plane] = { high, operation_raster{} };
  const render_options options{
    .region = area,
    .plane = plane,
    .measurements = { { measurement_kind::picker, measurement_space::input_rgb,
                        hit, high, true },
                      { measurement_kind::picker, measurement_space::input_rgb,
                        hit, high } },
    .readings = { high }
  };
  const auto result = render (options);
  const auto &before
      = std::get<picker_values> (result.observations.at (0).values);
  _close (before.mean[0], 1.75);
  _close (before.mean[1], 4064. / 4096);
  _close (before.mean[2], .75);
  const auto green = _green (neighbors);
  _close (std::get<picker_values> (result.observations.at (1).values).mean[1],
          green);
  _check (result.readings.at (high).as<bool> ());
  double weight = 0;
  for (int j = -4; j <= 4; ++j)
    for (int i = -4; i <= 4; ++i)
      if (const int r2 = i * i + j * j; r2 <= 20)
        weight += std::exp (-.5 * r2);
  for (const auto &[x, y] : { std::pair{ hit.x, hit.y }, std::pair{ 76, 82 } })
    {
      _close (result.pixels (x, y), .8 * 1.75 + .2 * green);
      _close (result.pixels (x, y, 1), green);
      _close (result.pixels (x, y, 2), .75);
      _check (result.pixels (x, y, 3) == 1);
      _close ((*result.plane) (x, y), (green / (.95 * .987) - 1) / weight);
    }
  if (neighbors == 30)
    return;
  const auto part = render ({ .region = { 74, 79, 3, 4 }, .plane = plane });
  _close (part.pixels (76, 82, 1), green);
  _close ((*part.plane) (76, 82), (*result.plane) (76, 82));
  auto view = view_of<highlights_settings> (
      high, highlights_view{ highlight_mask::clipped });
  _check (view.monitor_codes);
  const auto diagnostic
      = render ({ .region = area, .view = view, .readings = { high } });
  _check (diagnostic.readings.empty () && !diagnostic.plane);
  _close (diagnostic.pixels (hit.x, hit.y), .35);
  _close (diagnostic.pixels (hit.x, hit.y, 1), 1);
  _close (diagnostic.pixels (hit.x, hit.y, 2), .15);
  auto &op = image.stack.back ();
  op.opacity = 0;
  const auto blended = render (options);
  _close (blended.pixels (hit.x, hit.y, 1), 4064. / 4096);
  _close ((*blended.plane) (hit.x, hit.y), (*result.plane) (hit.x, hit.y));
  op.opacity = 1;
  op.params = highlights_settings{ .mode = opposed, .clip = 1.1f };
  _check (!render (options).readings.at (high).as<bool> ());
  op.params = highlights_settings{ .mode = clip };
  const auto clipped = render (options);
  _check (clipped.readings.empty ());
  _close (clipped.pixels (hit.x, hit.y), .8 + .2 * 4064 / 4096);
  _close (clipped.pixels (hit.x, hit.y, 1), 4064. / 4096);
  // linear clip flattens the processed levels to one before the raster
  _close ((*clipped.plane) (hit.x, hit.y), 1 / (19 * weight));
  // only the trailing partial 3x3 cell clips after this sensor crop
  image.stack.front ().params
      = rawprepare_settings{ .reference_gains = gains,
                             .borders = std::array{ 75, 0, 0, 69 } };
  op.params = highlights_settings{ .mode = segments };
  const auto edge
      = render ({ .region = { 0, 0, 8, 8 }, .readings = { high } });
  _check (edge.readings.at (high).as<bool> ());
  _close (edge.pixels (7, 7, 1), _green (0));
}
}

int
main (int argc, char **argv)
{
  cases::profile paths;
  _memory ();
  const auto device = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  const auto first = _fixture (paths, 30), second = _fixture (paths, 31);
  for (int n : { 30, 31 })
    {
      const auto &source = n == 30 ? first : second;
      const auto original = decode_source (source);
      _reconstruct (source, original, n, device);
      if (DT_TEST_RAWSPEED)
        {
          const auto raw = rawspeed_decoder.read ({ source, {}, {}, {} });
          _check (raw.facts.backend == raw_backend::rawspeed);
          _reconstruct (source, raw, n, device);
        }
      if (DT_TEST_LIBRAW)
        {
          input_facts metadata{};
          metadata.exif_orientation = original.facts.exif_orientation;
          _reconstruct (source,
                        decode_libraw ({ source, {}, {}, {} }, metadata), n,
                        device);
        }
    }
  _order (second, first);
  _views (second);
}
