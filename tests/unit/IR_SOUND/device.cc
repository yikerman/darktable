/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

// a device computes whatever a request can ask for in one chain, and gives
// what the host gives

#include "codecs/input.h"
#include "ops/crop/settings.h"
#include "ops/demosaic/settings.h"
#include "ops/exposure/settings.h"
#include "ops/overlay/settings.h"
#include "ops/retouch/settings.h"
#include "runtime/tiles.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include "tests/unit/support/render.h"

#include <cstdio>
#include <cstdlib>
#include <numeric>
#include <source_location>
#include <string_view>

using namespace dt;

static void
_check (bool value, std::source_location at = std::source_location::current ())
{
  if (!value)
    {
      std::fprintf (stderr, "failed line %u\n", at.line ());
      std::abort ();
    }
}

static void
_close (const std::optional<image_buffer> &a,
        const std::optional<image_buffer> &b, std::source_location at)
{
  _check (a.has_value () == b.has_value (), at);
  if (!a)
    return;
  _check (a->bounds () == b->bounds () && a->format () == b->format ()
              && a->grid () == b->grid (),
          at);
  const auto r = a->bounds ();
  for (int y = r.y; y < r.y + r.height; ++y)
    for (int x = r.x; x < r.x + r.width; ++x)
      for (int c = 0; c < a->channels (); ++c)
        {
          const float u = (*a) (x, y, c), v = (*b) (x, y, c);
          if (!(std::abs (u - v) <= 4e-4f * std::max (1.f, std::abs (u))))
            {
              std::fprintf (stderr, "%d %d %d: %g and %g\n", x, y, c, u, v);
              _check (false, at);
            }
        }
}

static void
_close (const observation &a, const observation &b, std::source_location at)
{
  _check (a.request == b.request && a.format == b.format && a.grid == b.grid,
          at);
  if (const auto *u = std::get_if<picker_values> (&a.values))
    {
      const auto &v = std::get<picker_values> (b.values);
      const float scale = a.format.model == color_model::lab ? 100 : 1;
      for (int c = 0; c < 3; ++c)
        _check (std::abs (u->mean[c] - v.mean[c]) < 1e-3f * scale
                    && std::abs (u->minimum[c] - v.minimum[c]) < 1e-3f * scale
                    && std::abs (u->maximum[c] - v.maximum[c]) < 1e-3f * scale,
                at);
      return;
    }
  // rounding can move a sample that lies on the edge of two bins
  const auto u = std::get<scope_counts> (a.values).values (),
             v = std::get<scope_counts> (b.values).values ();
  _check (u.size () == v.size ()
              && std::reduce (u.begin (), u.end ())
                     == std::reduce (v.begin (), v.end ()),
          at);
  std::int64_t moved = 0;
  for (std::size_t i = 0; i < u.size (); ++i)
    moved += std::abs (std::int64_t (u[i]) - std::int64_t (v[i]));
  _check (50 * moved <= std::reduce (u.begin (), u.end (), std::int64_t{}),
          at);
}

struct comparison
{
  const decoded_image &original;
  revision_resources available;
  backend device;

  tile_stats
  operator() (const edit &image, const render_options &options,
              std::source_location at = std::source_location::current ()) const
  {
    const auto request
        = capture_request (cases::valid (image), available, options);
    const auto render = [&] (backend where, tile_stats &stats)
      {
        return evaluate_tiled (request, original,
                               memory_budget (std::size_t (1) << 30),
                               { 64, 48, false, &stats, where });
      };
    tile_stats host, stats;
    const auto expected = render (backend::cpu, host);
    const auto actual = render (device, stats);
    _close (expected.pixels, actual.pixels, at);
    _close (expected.plane, actual.plane, at);
    _close (expected.detail, actual.detail, at);
    _check (expected.observations.size () == actual.observations.size (), at);
    for (std::size_t i = 0; i < actual.observations.size (); ++i)
      _close (expected.observations[i], actual.observations[i], at);
    _check (stats.tiles == host.tiles && stats.whole_frame == host.whole_frame,
            at);
    _check (stats.retry_code == 0 && host.device_tiles == 0
                && stats.device_tiles
                       == (device == backend::cpu ? 0 : stats.tiles),
            at);
    return stats;
  }
};

constexpr instance_id first{ 1 }, repaired{ 2 }, cut{ 3 }, layered{ 4 };
constexpr mask_id outline{ 1 }, band{ 2 }, both{ 3 };

static void
_picture (backend device)
{
  const pinned_source source (std::array<std::uint8_t, 1>{ 1 });
  auto pixels = image_buffer::allocate (
      { 0, 0, 157, 111 }, { color_model::rgb, channel_role::alpha });
  for (int y = 0; y < 111; ++y)
    for (int x = 0; x < 157; ++x)
      for (int c = 0; c < 4; ++c)
        pixels (x, y, c) = c == 3 ? .75f
                                  : .4f
                                        + .3f * std::sin (.11f * x + c)
                                              * std::cos (.07f * y - c);
  const auto original = cases::rgb_original (source.id (), pixels);
  comparison same{ original, {}, device };
  same.available.originals.emplace (source.id (), source);

  edit image{};
  image.source = source.id ();
  image.color.gamut = color_gamut::rec709;
  mask selection{ first, mask_group{ { outline, DT_MASKS_COMBINE_REPLACE },
                                     { band, DT_MASKS_COMBINE_PRODUCT } } };
  selection.refine = { .feather = 2, .contrast = .2f };
  image.masks
      = { { outline, { first, ellipse{ { .5f, .4f }, .3f, .2f, .3f, .1f } } },
          { band, { first, parametric{ guide::input, mask_channel::lab_l } } },
          { both, selection } };
  image.stack = { { first, exposure_settings{ .7f }, true, both },
                  { repaired,
                    ops::retouch_settings{
                        { { .shape = ellipse{ { .3f, .3f }, .08f, .08f },
                            .algorithm = ops::repair::clone,
                            .source = { .7f, .6f } } } } },
                  { cut, crop_settings{ .1f, .05f, .85f, .95f } } };
  const auto frame = photo_bounds (*cases::valid (image), original);

  same (image, { frame });
  render_options options{ frame };
  options.plane = both;
  same (image, options);
  options.format = { color_model::none, channel_role::coverage };
  same (image, options);

  // resampled, alone and with the plane
  for (const double scale : { .5, 1.75 })
    {
      render_options zoom;
      zoom.grid.scale = scale;
      zoom.region = photo_bounds (*cases::valid (image), original, zoom);
      same (image, zoom);
      zoom.plane = both;
      same (image, zoom);
    }

  // every kind of measurement in every space, between two steps and at the end
  for (const bool scaled : { false, true })
    {
      render_options measured;
      measured.grid.scale = scaled ? .5 : 1;
      measured.region
          = photo_bounds (*cases::valid (image), original, measured);
      measured.display = display_targets{ bind_target (
          { DT_COLORSPACE_SRGB, "", DT_INTENT_PERCEPTUAL, 0, 203 }) };
      const auto r = measured.region;
      for (const auto kind :
           { measurement_kind::picker, measurement_kind::histogram,
             measurement_kind::waveform })
        for (const auto space :
             { measurement_space::working, measurement_space::delivery,
               measurement_space::linear_rec709, measurement_space::lab })
          {
            measured.measurements.push_back ({ kind, space, r });
            measured.measurements.push_back (
                { kind, space, { 21, 17, 53, 40 }, first, true });
          }
      const auto stats = same (image, measured);
      _check (stats.whole_frame);
    }

  // a diagnostic picture, and a layer whose stage has another frame
  render_options shown{ frame };
  shown.view = view_of<ops::retouch_settings> (
      repaired, ops::retouch_view{ .layer = 1, .isolate = true });
  same (image, shown);
  image.stack.push_back (
      { layered, overlay_settings{ { {}, cut } }, true, {}, .5f });
  same (image, { frame });
}

static void
_raw (backend device)
{
  const cases::profile paths;
  cases::write_bayer (paths.home / "sensor.dng");
  const auto source = pinned_source::read (paths.home / "sensor.dng").value ();
  const auto original = decode_source (source);
  comparison same{ original, {}, device };
  same.available.originals.emplace (source.id (), source);
  edit image = *initial_edit (original);
  mask detailed{ cases::step<demosaic_settings> (image).id,
                 parametric{ guide::candidate, mask_channel::gray } };
  detailed.refine.details = .3f;
  image.masks.emplace (band, detailed);
  image.stack.back ().coverage = band;
  render_options options{ photo_bounds (image, original) };
  same (image, options);
  options.detail = true;
  options.plane = band;
  same (image, options);
  options.grid.scale = .5;
  options.region = photo_bounds (image, original, options);
  same (image, options);
}

int
main (int argc, char **argv)
{
  const auto device = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  _picture (device);
  _raw (device);
}
