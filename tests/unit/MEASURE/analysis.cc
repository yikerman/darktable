/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/analysis.h"
#include "codecs/input.h"
#include "ir/prepare.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/profile.h"

#include <cmath>
#include <stdexcept>

using namespace dt;

static int
_raw (const cases::profile &paths)
{
  const auto path = paths.output / "sensor.dng";
  cases::write_bayer (path, true);
  const auto original = pinned_source::read (path).value ();
  const auto decoded = decode_source (original);
  const auto h = analyze_raw (decoded);
  if (h.source != original.id () || h.domain != pixel_rect{ 1, 1, 5, 3 }
      || h.counts.at (64) || h.counts.at (100) || h.counts.at (200)
      || h.counts.at (68) != 1 || h.counts.at (1023) != 1)
    return 1;
  try
    {
      analyze_raw (decode_source (original, decode_quality::camera_preview));
      return 2;
    }
  catch (const std::invalid_argument &)
    {
    }

  exposure e{ .ev = 3, .deflicker = true, .percentile = 40, .target = -2 };
  try
    {
      deflicker_ev (h, source_id{}, e);
      return 3;
    }
  catch (const std::invalid_argument &)
    {
    }
  // the sixth and seventh of 15 active codes are 202 and 204
  const auto near = [&] (float expected)
    { return std::abs (deflicker_ev (h, h.source, e) - expected) < 1e-6f; };
  if (!near (-2.f - std::log2 (138.f / 959.f)))
    return 4;
  e.percentile = std::nextafter (40.f, 100.f);
  if (!near (-2.f - std::log2 (140.f / 959.f)))
    return 5;
  e.percentile = 100;
  if (!near (-2.f))
    return 6;

  edit image{};
  image.source = original.id ();
  image.input = input_kind::bayer;
  image.stack = { { instance_id{ 1 }, demosaic{} }, { instance_id{ 2 }, e } };
  revision_resources available;
  available.originals.emplace (image.source, original);
  for (auto view : { pixel_rect{ 0, 0, 3, 5 }, pixel_rect{ 1, 2, 1, 1 } })
    {
      render_options options{ view };
      options.exposure[image.source] = { 0, 1, true };
      const auto request = capture_request (
          std::make_shared<const edit> (image), available, options);
      const auto plan = prepare_render (request);
      const auto &stage = plan.stages.back ();
      const auto &step = stage.steps.back ();
      const auto &settings
          = std::get<exposure> (stage.image->stack[step.index].params);
      if (step.analysis != analysis_domain::full_raw || step.transform
          || step.input_window != view)
        return 7;
      const auto correction = deflicker_ev (h, stage.image->source, settings);
      const auto transform = resolve_exposure (
          settings, options.exposure.at (image.source), correction);
      if (!transform || transform->scale != .25f || settings.ev != 3)
        return 8;
    }
  return 0;
}

int
main ()
{
  const cases::profile paths;
  if (const int error = _raw (paths))
    return error;
  constexpr sample_grid grid{ .5, -.25, 1 };
  auto image = image_buffer::allocate (
      { 7, 13, 5, 3 }, { color_model::rgb, channel_role::alpha }, grid);
  for (int i = 0; i < 15; ++i)
    for (int c = 0; c < 4; ++c)
      image (7 + i % 5, 13 + i / 5, c) = cases::chart[i][c];

  measurement_request request{ measurement_kind::picker,
                               measurement_space::working,
                               { 7, 13, 2, 2 },
                               instance_id{ 19 } };
  const auto result = measure (image, request);
  const auto &p = std::get<picker_values> (result.values);
  if (result.request != request || result.format != image.format ()
      || result.grid != grid)
    return 9;
  if (p.minimum != std::array{ 0.f, -.25f, -.5f }
      || p.maximum != std::array{ 1.f, 1.f, 2.f }
      || p.mean != std::array{ .359375f, .4375f, .375f })
    return 10;
  request.region = { 10, 15, 1, 1 };
  const auto moved = measure (image, request);
  if (std::get<picker_values> (moved.values).mean
          != std::array{ 4.f, 2.f, .5f }
      || p.mean[0] != .359375f || image (10, 15, 0) != 4.f
      || image (10, 15, 3) != .75f)
    return 11;

  request = { measurement_kind::histogram,
              measurement_space::delivery,
              { 7, 13, 2, 2 } };
  const auto histogram = measure (image, request);
  const auto &counts = std::get<scope_counts> (histogram.values);
  if (histogram.request != request || counts.columns != 1
      || counts.at (0, 79) != 1 || counts.at (0, 31) != 1
      || counts.at (1, 255) != 2 || counts.at (2, 0) != 3)
    return 12;
  request.kind = measurement_kind::waveform;
  request.space = measurement_space::proof;
  const auto wave = measure (image, request);
  const auto &columns = std::get<scope_counts> (wave.values);
  if (wave.request != request || columns.columns != 2
      || columns.at (0, 79, 0) != 1 || columns.at (0, 79, 1)
      || columns.at (1, 255, 1) != 2)
    return 13;
  for (int c = 0; c < 3; ++c)
    for (int i = 0; i < scope_counts::bins; ++i)
      if (columns.at (c, i, 0) + columns.at (c, i, 1) != counts.at (c, i))
        return 14;

  auto lab = image_buffer::allocate (
      { -3, 4, 1, 1 }, { color_model::lab, channel_role::padding });
  lab (-3, 4, 0) = 50;
  lab (-3, 4, 1) = -128;
  lab (-3, 4, 2) = 128;
  request = { measurement_kind::histogram, measurement_space::working,
              lab.bounds () };
  const auto lab_histogram = measure (lab, request);
  const auto &bins = std::get<scope_counts> (lab_histogram.values);
  if (lab_histogram.format != lab.format () || bins.at (0, 127) != 1
      || bins.at (1, 0) != 1 || bins.at (2, 255) != 1)
    return 15;
  auto inks = image_buffer::allocate (
      lab.bounds (), { color_model::cmyk, channel_role::ink });
  try
    {
      measure (inks, request);
      return 16;
    }
  catch (const std::invalid_argument &)
    {
    }
  try
    {
      measure (image, request);
      return 17;
    }
  catch (const std::out_of_range &)
    {
    }
}
