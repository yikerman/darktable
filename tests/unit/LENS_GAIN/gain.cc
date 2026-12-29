/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/ashift/settings.h"
#include "ops/crop/settings.h"
#include "ops/exposure/settings.h"
#include "ops/lens/settings.h"
#include "runtime/frame_output.h"
#include "tests/unit/OP_crop/labels.h"

#include <cmath>
#include <limits>
#include <print>

using namespace dt;
using namespace dt::ops;
using cases::check;

namespace
{
constexpr int width = 120, height = 80;
constexpr instance_id lens_id{ 1 };
constexpr float light = .125f;

render_options
_eye ()
{
  return { .region = {},
           .view = view_of<lens_settings> (lens_id, lens_view{}),
           .display
           = display_targets{ bind_target ({ DT_COLORSPACE_LIN_REC709, "",
                                             DT_INTENT_PERCEPTUAL, 0, 406 }) },
           .show_mask = true };
}

evaluated_image
_tiled (const cases::labels &photo, const request_ptr &request, backend device)
{
  const auto render = [&] (bool serial)
    {
      tile_stats stats;
      auto result
          = evaluate_tiled (request, photo.image, memory_budget (32 << 20),
                            { 31, 19, serial, &stats, device });
      check (stats.whole_frame == serial && !stats.retry_code
             && (serial ? stats.tiles == 1 : stats.tiles > 1));
      if (device != backend::cpu)
        check (stats.device_tiles == stats.tiles && stats.submitted
               && stats.uploaded && stats.downloaded);
      std::println ("backend {} tiles {} device tiles {} kernels {}",
                    int (device), stats.tiles, stats.device_tiles,
                    stats.submitted);
      return result;
    };
  const auto whole = render (true);
  auto result = render (false);
  check (whole.plane && result.plane
         && cases::same (*result.plane, *whole.plane, 2e-5f)
         && cases::same (result.pixels, whole.pixels, 2e-5f));
  return result;
}

void
_close (double found, double expected,
        std::source_location at = std::source_location::current ())
{
  check (std::abs (found - expected) < 2e-4, at);
}

void
_manual (const cases::labels &photo, lens_settings lens, backend target)
{
  const auto image = photo.photo ({ { lens_id, lens } });
  auto options = _eye ();
  options.measurements = { { measurement_kind::picker,
                             measurement_space::working,
                             { 0, 0, 1, 1 },
                             lens_id } };
  const auto preview = photo.request (image, options);
  const auto result = _tiled (photo, preview, target);
  const auto &sample
      = std::get<picker_values> (result.observations.at (0).values);
  _close (sample.mean[0],
          (1 + 2 * lens.v_strength * lens.v_steepness) * light);
  const render_options file{ .region = {},
                             .purpose = render_purpose::export_file };
  const auto ordinary = photo.render (image, file);
  check (!ordinary.plane
         && cases::same (ordinary.pixels, result.pixels, 2e-5f));
  // 568e41788a lens.cc:2288-2305 and gamma.c:249-257. compare the
  // continuous curve with the interpolated 512-entry table
  const double b = 1 + 10 * lens.v_radius;
  for (const auto mix : { 0.f, .3f, 1.f })
    {
      options.mask_mix = mix;
      const auto display
          = make_frame (*photo.request (image, options), result);
      check (display.monitor_codes && display.mask_displayed);
      const auto codes = encode_frame (display);
      for (auto [x, y] :
           { std::pair{ 0, 0 }, { 5, 9 }, { 31, 39 }, { 60, 40 } })
        {
          const double t
              = std::hypot (x - 60., y - 40.) / std::hypot (60., 40.);
          const double gain = 2 * lens.v_strength * lens.v_steepness
                              * (1 - std::tanh (b * (1 - t)) / std::tanh (b));
          const double rgb = (1 + gain) * light;
          const double gray = std::lerp (rgb, gain, double (mix));
          const double encoded = gray <= .0031308
                                     ? 12.92 * gray
                                     : 1.055 * std::pow (gray, 1 / 2.4) - .055;
          const double blue = (1 - gain) * encoded;
          _close ((*result.plane) (x, y), gain / 2);
          _close (result.pixels (x, y), rgb);
          _close (result.pixels (x, y, 3), .5);
          _close (codes (x, y, 0), blue + gain);
          _close (codes (x, y, 1), blue + gain);
          _close (codes (x, y, 2), blue);
          _close (codes (x, y, 3), 1);
        }
    }
  check (make_cache_key (*preview, photo.image)
         != make_cache_key (*photo.request (image), photo.image));
}

void
_warp (const cases::labels &photo, backend target)
{
  const lens_settings manual{ .method = lens_method::manual,
                              .v_strength = 1,
                              .v_radius = 0,
                              .v_steepness = 1 };
  const ashift_settings turn{ .rotation = 90, .cropmode = ashift_crop::off };
  auto image = photo.photo ({ { lens_id, manual },
                              { instance_id{ 2 }, exposure_settings{ 1 } },
                              { instance_id{ 3 }, turn } });
  auto options = _eye ();
  const auto full = photo.request (image, options);
  const auto result = _tiled (photo, full, target);
  // later exposure is absent from the mask view, later geometry remains
  check (result.pixels.bounds () == pixel_rect{ 0, 0, height, width });
  _close ((*result.plane) (height - 1, 0), 1);
  _close (result.pixels (height - 1, 0), 3 * light);
  _close (photo.render (image).pixels (height - 1, 0), 6 * light);

  options.grid = { .5 };
  const auto small = photo.request (image, options);
  const auto reduced = _tiled (photo, small, target);
  const auto codes = encode_frame (make_frame (*small, reduced));
  const int x = height / 2 - 1;
  check ((*reduced.plane) (x, 0) > .9f);
  _close (codes (x, 0) - codes (x, 0, 2), 2 * (*reduced.plane) (x, 0));
  image.stack.push_back (
      { instance_id{ 4 }, crop_settings{ .left = .25f, .top = .25f } });
  options.grid = {};
  const auto cropped = _tiled (photo, photo.request (image, options), target);
  _close ((*cropped.plane) (0, 0), (*result.plane) (height / 4, width / 4));
}

void
_boundary (const cases::labels &photo)
{
  const auto image = photo.photo ({ { lens_id, lens_settings{} } });
  auto options = _eye ();
  const auto reference = photo.request (image, options);
  auto file = options;
  file.purpose = render_purpose::export_file;
  file.display.reset ();
  check (cases::rejects ([&] { photo.request (image, file); }));
  options.view->mask_scale = 1;
  check (make_cache_key (*reference, photo.image, cache_stage::display)
         != make_cache_key (*photo.request (image, options), photo.image,
                            cache_stage::display));
  for (const float value :
       { 0.f, -1.f, std::numeric_limits<float>::infinity () })
    {
      options.view->mask_scale = value;
      check (cases::rejects ([&] { photo.request (image, options); }));
    }
}
}

int
main (int argc, char **argv)
{
  const auto target = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  cases::labels photo (width, height);
  auto &pixels = std::get<image_buffer> (photo.image.pixels);
  for (int y = 0; y < height; ++y)
    for (int x = 0; x < width; ++x)
      for (int c = 0; c < 3; ++c)
        pixels (x, y, c) = light;
  _manual (photo, { .method = lens_method::manual }, target);
  _manual (photo,
           { .method = lens_method::manual,
             .v_strength = .6f,
             .v_radius = 0,
             .v_steepness = .75f },
           target);
  _manual (photo,
           { .method = lens_method::manual,
             .v_strength = 1,
             .v_radius = .5f,
             .v_steepness = 1 },
           target);
  _warp (photo, target);
  _boundary (photo);
}
