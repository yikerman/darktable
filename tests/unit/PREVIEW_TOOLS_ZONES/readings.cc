/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/colorize/settings.h"
#include "ops/colorzones/settings.h"
#include "ops/crop/settings.h"
#include "ops/exposure/settings.h"
#include "ops/retouch/settings.h"
#include "runtime/dispatch.h"
#include "runtime/frame_output.h"
#include "tests/unit/COLOR_BOUNDARY/check.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/operations.h"
#include "tests/unit/support/render.h"

#include <numbers>

using namespace dt;
using namespace dt::ops;
using cases::check;
using cases::close;

namespace
{
void
_swatches ()
{
  // 568e41788a common/histogram.c:138-160 and common/color_picker.c:52-62
  constexpr std::array swatches{
    std::array{ 50.f, 16.f, 1.f }, std::array{ 50.f, 16.f, -1.f },
    std::array{ -5.f, 0.f, 0.f },  std::array{ 101.f, 200.f, 0.f },
    std::array{ 75.f, 0.f, 64.f }, std::array{ 25.f, 0.f, -64.f }
  };
  auto lab
      = image_buffer::allocate ({ 7, 11, int (swatches.size ()), 1 },
                                { color_model::lab, channel_role::alpha });
  const auto op = present (bind_operation (colorzones_settings{}));
  std::array<std::array<int, 256>, 3> bins{};
  for (int i = 0; const auto &[l, a, b] : swatches)
    {
      lab (7 + i, 11, 0) = l;
      lab (7 + i, 11, 1) = a;
      lab (7 + i, 11, 2) = b;
      lab (7 + i, 11, 3) = .5;
      ++i;
      const double h = std::atan2 (b, a) / (2 * std::numbers::pi);
      ++bins[0][std::clamp (int (l * 2.55), 0, 255)];
      ++bins[1][std::min (
          255, int (255 * std::hypot (a, b) / (128 * std::numbers::sqrt2)))];
      ++bins[2][int (255 * (h > 0 ? h : 1 + h))];
    }
  device_stats stats{};
  device_chain chain (stats, memory_budget (1 << 20), {});
  const auto report = report_for (op.spec->name);
  check (report);
  const auto reading
      = report (chain, lab, op.settings, cases::context_of (lab));
  const auto &hist = reading.as<scope_counts> ();
  for (int c = 0; c < 3; ++c)
    for (int i = 0; i < 256; ++i)
      check (hist.at (c, i) == unsigned (bins[c][i]));

  const auto pick = measure (
      chain, lab,
      { measurement_kind::picker, measurement_space::lch, { 7, 11, 2, 1 } });
  const auto &v = std::get<picker_values> (pick.values);
  close (v.mean[0], 50, 1e-6);
  close (v.mean[1], std::sqrt (257.), 1e-6);
  close (v.mean[2], .5, 1e-6);
  close (v.minimum[2], std::atan (1. / 16.) / (2 * std::numbers::pi), 1e-6);
  close (v.maximum[2], 1 - v.minimum[2], 1e-6);
}

constexpr instance_id exposure{ 1 }, zones{ 2 }, later{ 3 }, crop{ 4 };
constexpr mask_id mask{ 1 };

struct scene
{
  pinned_source source{ std::array<std::uint8_t, 1>{ 9 } };
  revision_resources assets{};
  image_buffer input = image_buffer::allocate (
      { 7, 13, 5, 3 }, { color_model::rgb, channel_role::alpha });
  decoded_image original = cases::rgb_original (source.id (), input);
  edit image{};
  render_options options{};

  scene ()
  {
    for (int y = 13; y < 16; ++y)
      for (int x = 7; x < 12; ++x)
        for (int c = 0; c < 4; ++c)
          input (x, y, c) = c == 3 ? .375f : (x - 7) / 16.f;
    assets.originals.emplace (source.id (), source);
    image.source = source.id ();
    image.working = original.facts.working;
    colorzones_settings settings{ .channel = zone_axis::lightness };
    settings.curves[0] = { { 0, .5 }, { 1, .75 } };
    image.stack = { { exposure, exposure_settings{ 1 } },
                    { zones, settings, true, mask },
                    { later, colorize_settings{} },
                    { crop, crop_settings{ .2f, 0, .8f, 1 } } };
    image.masks.emplace (mask, dt::mask{ zones, 0.f });
    options.display = display_targets{ bind_target (image.output) };
    options.region = photo_bounds (image, original);
    options.readings.insert (zones);
  }

  request_ptr
  request () const
  {
    return capture_request (cases::valid (image), assets, options);
  }
};

void
_selection ()
{
  scene s;
  render_dispatch engine;
  const auto normal = engine.render (s.request (), s.original);
  check (!normal.plane && normal.readings.contains (zones));
  auto &options = s.options;
  options.view = view_of<colorzones_settings> (zones, colorzones_view{});
  check (cases::refuses ([&] { s.request (); }));
  options.show_mask = true;
  const auto request = s.request ();
  const auto &needed
      = request->closure.inputs.at (request->closure.order.back ());
  check (needed.masks.empty () && !needed.candidates.contains (later));
  const auto shown = engine.render (request, s.original);
  const auto frame = make_frame (*request, shown);
  check (frame.mask_displayed && shown.plane && !shown.channel);
  const auto codes = encode_frame (frame);
  check (shown.pixels.bounds ().width == 3);
  const auto r = options.region;
  for (int i = 0; i < 3; ++i)
    {
      const float light = (i + 1) / 8.f;
      const double coverage = (116 * std::cbrt (light) - 16) / 100;
      for (int c = 0; c < 3; ++c)
        close (shown.pixels (r.x + i, r.y, c), light, 1e-6);
      check (shown.pixels (r.x + i, r.y, 3) == .375f);
      close ((*shown.plane) (r.x + i, r.y), coverage, .0002);
      close (codes (r.x + i, r.y, 0) - codes (r.x + i, r.y, 2), coverage,
             .0002);
    }
  check (normal.pixels (r.x, r.y, 0) != shown.pixels (r.x, r.y, 0));
  render_stats stats;
  check (engine.render (request, s.original, {}, &stats).plane
         && stats.reused);
  options.view = view_of<colorzones_settings> (
      zones, colorzones_view{ zone_axis::hue });
  const auto other = engine.render (s.request (), s.original, {}, &stats);
  check (!stats.reused && (*other.plane) (r.x, r.y) == 0);
  options.plane = mask;
  check (cases::refuses ([&] { s.request (); }));
  options.plane.reset ();
  options.display.reset ();
  options.purpose = render_purpose::export_file;
  check (cases::refuses ([&] { s.request (); }));
  options.view.reset ();
  options.show_mask = false;
  const auto exported = engine.render (s.request (), s.original);
  check (!exported.plane && exported.readings.empty ());
  close (exported.pixels (r.x, r.y, 0), normal.pixels (r.x, r.y, 0), 1e-6);
  options.purpose = render_purpose::preview;
  options.display = display_targets{ bind_target (s.image.output) };
  options.show_mask = true;
  check (cases::refuses ([&] { s.request (); }));
  s.image.stack[2].params = retouch_settings{};
  options.view = view_of<retouch_settings> (later, retouch_view{});
  check (cases::refuses ([&] { s.request (); }));
}

void
_grids ()
{
  scene s;
  auto &options = s.options;
  options.grid = { .5 };
  options.filters.scaling = pixel_filter::bilinear;
  options.region = { 0, 0, 1, 1 };
  options.through = zones;
  options.measurements = { { measurement_kind::picker,
                             measurement_space::lch,
                             { 11, 15, 1, 1 },
                             zones,
                             true },
                           { .kind = measurement_kind::picker,
                             .space = measurement_space::lch,
                             .region = { 2, 1, 1, 1 },
                             .through = zones,
                             .before = true,
                             .grid = measurement_grid::preview },
                           { .kind = measurement_kind::picker,
                             .space = measurement_space::working,
                             .region = { 2, 1, 1, 1 },
                             .through = exposure,
                             .grid = measurement_grid::preview } };
  options.measurements.push_back ({ .kind = measurement_kind::picker,
                                    .space = measurement_space::working,
                                    .region = { 2, 1, 1, 1 },
                                    .through = zones,
                                    .before = true,
                                    .denoise = true,
                                    .grid = measurement_grid::preview });
  for (const auto serial : { false, true })
    {
      memory_budget budget (16 << 20);
      std::optional<scope_counts> kept;
      {
        const auto result = evaluate_tiled (s.request (), s.original, budget,
                                            { 2, 1, serial });
        const auto &read = result.observations;
        check (read.size () == 4 && read[0].grid == sample_grid{}
               && read[1].grid == options.grid
               && read[2].grid == options.grid);
        // the half-size right edge has one tap on x=3 and seven eighths on x=4
        const auto mean = [&] (int i)
          { return std::get<picker_values> (read[i].values).mean[0]; };
        close (mean (0), 116 * std::cbrt (.5) - 16, 1e-5);
        close (mean (1), 116 * std::cbrt (31. / 64) - 16, 1e-5);
        close (mean (2), 31. / 64, 1e-6);
        // the clamped edge combines the binomial taps into 1, 4, 11
        close (mean (3), (5. + 4 * 20 + 11 * 31) / (64 * 16), 1e-6);
        kept = result.readings.at (zones).as<scope_counts> ();
        unsigned total = 0;
        for (int i = 0; i < 256; ++i)
          total += kept->at (0, i);
        check (total == 15);
      }
      check (budget.used () == kept->values ().size_bytes ());
      kept.reset ();
      check (budget.used () == 0);
    }
}
}

int
main ()
{
  _swatches ();
  _selection ();
  _grids ();
}
