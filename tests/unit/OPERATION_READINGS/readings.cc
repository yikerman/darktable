/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "chart.h"
#include "codecs/input.h"
#include "ops/atrous/settings.h"
#include "ops/colorharmonizer/palette.h"
#include "ops/contrastntexture/settings.h"
#include "ops/exposure/settings.h"
#include "ops/highlights/settings.h"
#include "ops/hotpixels/settings.h"
#include "ops/rgbcurve/settings.h"
#include "ops/rgblevels/settings.h"
#include "ops/satcurvergb/settings.h"
#include "ops/tonecurve/settings.h"
#include "ops/toneequal/settings.h"
#include "runtime/dispatch.h"
#include "runtime/frame_output.h"
#include "tests/unit/support/edits.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <numeric>
#include <source_location>
#include <stdexcept>

using namespace dt;
using namespace dt::ops;

static void
_check (bool ok, std::source_location at = std::source_location::current ())
{
  if (!ok)
    throw std::runtime_error (
        std::format ("reading failed at {}", at.line ()));
}

static void
_displays ()
{
  const pinned_source source (std::array<std::uint8_t, 1>{ 3 });
  revision_resources files;
  files.originals.emplace (source.id (), source);
  edit image{};
  image.source = source.id ();
  const auto original = cases::tone_chart (source.id (), .75f);
  constexpr instance_id id{ 1 };
  render_options options{ .region = original.rgb ().bounds (),
                          .through = id,
                          .display
                          = display_targets{ bind_target (image.output) } };
  const auto show
      = [&] (operation_values p, std::optional<operation_view> view)
    {
      image.stack = { { id, std::move (p) } };
      options.view = std::move (view);
      const auto request
          = capture_request (cases::valid (image), files, options);
      const auto result = evaluate_photo (request, original);
      const auto frame = make_frame (*request, result);
      const auto codes = encode_frame (frame);
      if (options.view)
        {
          for (int c = 0; c < 3; ++c)
            _check (codes (0, 0, c) == result.pixels (0, 0, c));
        }
      else
        _check (!frame.monitor_codes && codes (16, 16, 3) == .75f);
      return frame;
    };
  const auto photo = [&] { return show (contrastntexture_settings{}, {}); };
  const auto contrast = [&]
    {
      return show (
          contrastntexture_settings{},
          view_of<contrastntexture_settings> (id, contrastntexture_view{}));
    };
  _check (encode_frame (photo ()) (16, 16) > .5f);
  _check (std::lround (255 * encode_frame (contrast ()) (16, 16)) == 128);
  const auto mask
      = show (toneequal_settings{ .method = toneequal_method::mean,
                                  .details = toneequal_filter::none },
              view_of<toneequal_settings> (id, toneequal_view{ true }));
  _check (std::lround (255 * encode_frame (mask) (16, 16)) == 128);

  const auto saturation = [&] (const pinned_asset &profile)
    {
      const auto frame
          = show (satcurvergb_settings{},
                  view_of<satcurvergb_settings> (id, satcurvergb_view{}));
      const auto codes = encode_frame (frame);
      _check (codes (0, 0, 1) < codes (0, 0));
      const auto expected = transformed (
          rgb_transform (profile, linear_icc (DT_COLORSPACE_LIN_REC2020)),
          codes);
      for (int c = 0; c < 3; ++c)
        _check (std::abs (frame.pixels (0, 0, c) - expected (0, 0, c))
                < .0002f);
    };
  const auto srgb = builtin_icc (DT_COLORSPACE_SRGB);
  saturation (srgb);
  const auto linear = std::pow ((.5 + .055) / 1.055, 2.4);
  for (const float peak : { 203.f, 812.f })
    {
      const auto wide
          = bind_target ({ DT_COLORSPACE_LIN_REC2020, "",
                           DT_INTENT_RELATIVE_COLORIMETRIC, 0, peak });
      if (peak > 203)
        image.output = wide.settings;
      options.display = display_targets{ wide };
      _check (contrast ().pixels (16, 16) == .5f);
      const auto plain = photo ();
      options.display->tones = window_encoding::srgb;
      const auto managed = contrast ();
      _check (std::abs (managed.pixels (16, 16) - linear) < 1e-5
              && encode_frame (managed) (16, 16) == .5f);
      const auto restored = photo ();
      _check (restored.pixels (16, 16) == plain.pixels (16, 16));
      _check (std::abs (restored.pixels (31, 31) - (peak > 203 ? 2 : 1))
              < 1e-5);
      saturation (srgb);
    }

  const auto icc = bind_target (
      { DT_COLORSPACE_FILE, "", DT_INTENT_RELATIVE_COLORIMETRIC, 0, 203 },
      builtin_icc (DT_COLORSPACE_BRG));
  options.display = display_targets{ icc };
  _check (options.display->window_profile () == icc);
  saturation (*icc.profile);
}

static void
_histograms ()
{
  constexpr pixel_rect bounds{ 0, 0, 64, 48 };
  constexpr auto total = bounds.width * bounds.height;
  const pinned_source source (std::array<std::uint8_t, 1>{ 4 });
  revision_resources files;
  files.originals.emplace (source.id (), source);
  edit image{};
  image.source = source.id ();
  input_facts facts{};
  facts.full = facts.active = bounds;
  facts.working = image.working;
  auto rgb = image_buffer::allocate (
      bounds, { color_model::rgb, channel_role::alpha });
  for (int y = 0; y < bounds.height; ++y)
    for (int x = 0; x < bounds.width; ++x)
      {
        rgb (x, y, 0) = .125f;
        rgb (x, y, 1) = .25f;
        rgb (x, y, 2) = .375f;
        rgb (x, y, 3) = .5f;
      }
  const decoded_image original{ source.id (), facts, rgb };
  image.stack
      = { { { 1 }, rgblevels_settings{} },
          { { 2 }, exposure_settings{ .ev = 1 } },
          { { 3 }, rgbcurve_settings{} },
          { { 4 }, rgblevels_settings{}, false },
          { { 5 }, satcurvergb_settings{} },
          { { 6 }, colorharmonizer_settings{} },
          { { 7 }, toneequal_settings{ .details = toneequal_filter::none } },
          { { 8 }, atrous_settings{} } };
  render_options options{
    .region = { 1, 1, 7, 5 },
    .readings = { { 1 }, { 3 }, { 4 }, { 5 }, { 6 }, { 7 }, { 8 } }
  };
  render_dispatch engine ({ .edge = 8 });
  const auto request = capture_request (cases::valid (image), files, options);
  const auto result = engine.render (request, original);
  const auto &m = result.readings;
  _check (!m.contains ({ 4 }) && m.size () == 6
          && result.observations.empty ());
  for (int c = 0; c < 3; ++c)
    {
      _check (m.at ({ 1 }).as<scope_counts> ().at (c, 255 * (c + 1) / 8)
              == total);
      _check (m.at ({ 3 }).as<scope_counts> ().at (c, 255 * (c + 1) / 4)
              == total);
    }
  const auto &sat = m.at ({ 5 }).as<scope_counts> ();
  _check (std::accumulate (sat.values ().begin (), sat.values ().end (), 0)
              == total
          && sat.at (0, 0) == 0);
  const auto &harmony = m.at ({ 6 }).as<harmony_histogram> ();
  _check (std::ranges::count_if (harmony, [] (float n) { return n > 0; })
          == 1);
  const auto &tone = m.at ({ 7 }).as<toneequal_reading> ();
  _check (std::accumulate (tone.histogram.begin (), tone.histogram.end (), 0)
          == total);
  const auto &frame = m.at ({ 8 }).as<operation_frame> ();
  _check (frame.bounds == tag<space::input> (bounds) && frame.scale == 1
          && !frame.facts && !frame.render);
  render_stats stats{};
  const auto hit = engine.render (request, original, {}, &stats);
  _check (stats.reused
          && hit.readings.at ({ 1 }).as<scope_counts> ().at (0, 31) == total);
  options.readings.clear ();
  const auto plain = engine.render (
      capture_request (cases::valid (image), files, options), original);
  _check (plain.readings.empty ());
  for (int c = 0; c < 4; ++c)
    _check (std::abs (result.pixels (3, 3, c) - plain.pixels (3, 3, c))
            < 1e-5f);

  // neutral Y = (66/116)^3 is L* 50 in every linear working space
  for (int y = 0; y < bounds.height; ++y)
    for (int x = 0; x < bounds.width; ++x)
      for (int c = 0; c < 3; ++c)
        rgb (x, y, c) = std::pow (66.f / 116, 3.f);
  image.stack
      = { { { 9 }, rgbcurve_settings{ .compensate_middle_grey = true } },
          { { 10 }, tonecurve_settings{} } };
  options.readings = { { 9 }, { 10 } };
  const auto middle = evaluate_photo (
      capture_request (cases::valid (image), files, options), original);
  for (int c = 0; c < 3; ++c)
    _check (middle.readings.at ({ 9 }).as<scope_counts> ().at (c, 127)
            == total);
  _check (middle.readings.at ({ 10 }).as<scope_counts> ().at (0, 127)
          == total);
}

static void
_sensor (bool clipped)
{
  constexpr pixel_rect area{ 0, 0, 96, 80 };
  const pinned_source source (std::array<std::uint8_t, 1>{ 5 });
  revision_resources files;
  files.originals.emplace (source.id (), source);
  input_facts facts{ .decoder = image_decoder::bayer,
                     .full = area,
                     .active = area,
                     .cfa = { { 0, 1, 1, 2 } },
                     .white = 4096 };
  auto codes = sample_buffer<std::uint16_t>::allocate (
      area, { color_model::none, channel_role::sensor });
  for (int y = 0; y < area.height; ++y)
    for (int x = 0; x < area.width; ++x)
      codes (x, y) = 64;
  codes (16, 16) = 2048;
  codes (31, 31) = clipped ? 4096 : 2048;
  const decoded_image original{ source.id (), facts, codes };
  auto image = *initial_edit (original);
  const auto high = cases::step<highlights_settings> (image).id;
  auto &meter = cases::step<exposure_settings> (image);
  const auto exposure = meter.id;
  meter.params = exposure_settings{ .deflicker = true,
                                    .percentile = 100,
                                    .target = -2 };
  meter.enabled = true;
  constexpr instance_id hot{ 77 };
  const auto root = present (insert_default (
      image, { hot, hotpixels_settings{ .markfixed = true } }));
  render_dispatch engine ({ .edge = 16 });
  for (double scale : { 1., .5 })
    {
      render_options options{ .region = area,
                              .grid = { scale },
                              .readings = { high, hot, exposure } };
      options.region = photo_bounds (*root, original, options);
      const auto request = capture_request (root, files, options);
      render_stats stats{};
      const auto full = engine.render (request, original, {}, &stats);
      _check (!stats.reused && stats.tiles.tiles > 1);
      const auto check = [&] (const evaluated_image &result)
        {
          const auto &r = result.readings;
          _check (r.at (high).as<bool> () == clipped);
          if (!clipped)
            _check (r.at (hot).as<std::uint32_t> () == 2);
          _check (r.at (exposure).as<float> () == (clipped ? -2.f : -1.f));
        };
      check (full);
      check (engine.render (request, original, {}, &stats));
      _check (stats.reused);
      std::stop_source stop;
      stop.request_stop ();
      try
        {
          engine.render (request, original, stop.get_token ());
          _check (false);
        }
      catch (const job_canceled &)
        {
        }
      options.quality = render_quality::proxy;
      _check (engine.render (capture_request (root, files, options), original)
                  .readings.empty ());
      options.quality = render_quality::full;
      for (const auto purpose :
           { render_purpose::thumbnail, render_purpose::export_file })
        {
          options.purpose = purpose;
          const auto clean = engine.render (
              capture_request (root, files, options), original);
          _check (clean.readings.empty ());
          if (!clipped && scale == 1)
            {
              bool different = false;
              for (int y = 0; y < area.height; ++y)
                for (int x = 0; x < area.width; ++x)
                  different
                      |= std::abs (clean.pixels (x, y) - full.pixels (x, y))
                         > .01f;
              _check (different);
            }
        }
    }
}

int
main ()
{
  _displays ();
  _histograms ();
  _sensor (true);
  _sensor (false);
}
