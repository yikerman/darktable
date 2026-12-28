/*
    This file is part of darktable,
    Copyright (C) 2020-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/channelmixerrgb/checker.h"
#include "tests/unit/UPGRADE/sample.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/operations.h"

#include <cmath>
#include <source_location>

using namespace dt;
using namespace dt::ops::calibration;
using s = channelmixerrgb_settings;
using lamp = scene_illuminant;
using model = ops::calibration_space;

static void
_check (bool ok, std::source_location where = std::source_location::current ())
{
  if (!ok)
    throw std::runtime_error ("calibration failed at line "
                              + std::to_string (where.line ()));
}

static void
_roundtrip (const s &p)
{
  edit image;
  _check (valid_operation (p));
  image.stack = { { instance_id{ 1 }, p } };
  auto restored = decode_edit (encode_edit (cases::valid (image)));
  _check (*restored == image);
}

static void
_settings ()
{
  auto v1 = decode_edit (
      cases::read_bytes (std::filesystem::path (DT_FIXTURES) / "v1.edit"));
  edit expected;
  expected.stack = { { instance_id{ 1 }, s{ lamp::custom, .375f, .25f } } };
  _check (*v1 == expected && *decode_edit (encode_edit (v1)) == expected);
  _check (defaults (s::name).as<s> () == s{});
  _check (!valid_operation (s{ lamp::manual, .5f, .6f }));
  _check (!valid_operation (s{ .temperature = 0 }));
  _check (!valid_operation (s{
      .adaptation = model::nonlinear, .temperature = 1667, .tint = .135f }));
  _check (!valid_operation (s{ .checker_box = { -1 } }));
  for (auto i : { lamp::daylight, lamp::black_body, lamp::incandescent,
                  lamp::fluorescent, lamp::led, lamp::equal_energy,
                  lamp::pipeline, lamp::manual })
    {
      for (float t : { 1667.f, 3000.f, 5003.f, 9000.f, 25000.f })
        {
          s p{
            .illuminant = i, .temperature = t, .fluorescent = 11, .led = 8
          };
          _roundtrip (p);
          auto w = light (p);
          auto xy = chromaticity (coordinates (w));
          _check (std::abs (w.x - xy.x) < 1e-6f
                  && std::abs (w.y - xy.y) < 1e-6f);
        }
    }
  _check (light (s{ lamp::fluorescent }).x == .40910f);
  _check (light (s{ lamp::led }).y == .3236f);
  _check (std::round (correlated_temperature (light (s{})).temperature)
          == 5003);
}

static void
_mixer (backend target)
{
  const std::array patches{ triple{ .18f, .18f, .18f },
                            triple{ 1, .06f, .04f },
                            triple{ .04f, .78f, .07f },
                            triple{ .02f, .05f, 1.1f }, triple{ 3, 3, 3 } };
  auto input
      = image_buffer::allocate ({ 0, 0, int (patches.size ()), 1 },
                                { color_model::rgb, channel_role::alpha });
  for (int x = 0; x < int (patches.size ()); ++x)
    {
      for (int c = 0; c < 3; ++c)
        input (x, 0, c) = patches[x][c];
      input (x, 0, 3) = .125f * x;
    }
  for (auto space : { DT_COLORSPACE_LIN_REC709, DT_COLORSPACE_LIN_REC2020 })
    {
      const auto context = cases::context_of (input, {}, space);
      const auto run = [&] (const s &p)
        {
          _roundtrip (p);
          auto result
              = run_operation (input, present (bind_operation (p)), context,
                               target, memory_budget{ 1 << 20 });
          _check (result.stats.target == target);
          for (int x = 0; x < int (patches.size ()); ++x)
            _check (result.pixels (x, 0, 3) == input (x, 0, 3));
          return result.pixels;
        };
      // a normalized addition to the first cone changes XYZ along column
      // one of inverse CAT16 by a quarter of the M-L difference
      const auto &profile = working_profile (space);
      s p{ .illuminant = lamp::pipeline,
           .red = { 1.5f, .5f, 0 },
           .normalize_red = true };
      const auto mixed = run (p);
      for (int i = 0; i < int (patches.size ()); ++i)
        {
          const auto [r, g, b] = patches[i];
          auto v = applied (matrix_of (profile.to_xyz), { { r, g, b } });
          const auto delta
              = (-.651556 * v.n[0] + .554241 * v.n[1] + .097315 * v.n[2]) / 4;
          v.n[0] += 1.862068 * delta;
          v.n[1] += .387520 * delta;
          v.n[2] -= .015841 * delta;
          const auto rgb = applied (matrix_of (profile.from_xyz), v);
          for (int c = 0; c < 3; ++c)
            _check (std::abs (mixed (i, 0, c) - rgb.n[c]) < 2e-5);
        }
      const auto warm = run (
          s{ .illuminant = lamp::incandescent, .adaptation = model::xyz });
      const auto compressed = run (s{ .illuminant = lamp::pipeline,
                                      .adaptation = model::xyz,
                                      .gamut = 1 });
      const auto luminance = run (s{ .illuminant = lamp::pipeline,
                                     .adaptation = model::xyz,
                                     .gray = { 0, 1, 0 } });
      for (int i = 0; i < int (patches.size ()); ++i)
        {
          const auto [r, g, b] = patches[i];
          const auto xyz
              = applied (matrix_of (profile.to_xyz), { { r, g, b } });
          _check (std::abs (luminance (i, 0, 0) - xyz.n[1]) < 2e-5);
          const auto mapped
              = applied (matrix_of (profile.to_xyz),
                         { { compressed (i, 0, 0), compressed (i, 0, 1),
                             compressed (i, 0, 2) } });
          _check (std::abs (mapped.n[1] - xyz.n[1]) < 2e-5);
          const auto expected = applied (
              matrix_of (profile.from_xyz),
              { { xyz.n[0] * .964212 * .40745 / .44757, xyz.n[1],
                  xyz.n[2] * .825188 * .40745 / (1 - .44757 - .40745) } });
          for (int c = 0; c < 3; ++c)
            _check (std::abs (warm (i, 0, c) - expected.n[c]) < 4e-5);
        }
      _check (compressed (1, 0, 0) < patches[1][0]);
      const auto &presets = operation (s::name).presets;
      _check (presets.size () == 10);
      for (const auto &entry : presets)
        {
          const auto values = preset (s::name, entry).as<s> ();
          const auto image = run (values);
          if (values.gray != triple{})
            {
              for (int i = 0; i < 5; ++i)
                _check (image (i, 0, 0) == image (i, 0, 1)
                        && image (i, 0, 1) == image (i, 0, 2));
            }
          else
            {
              for (int i = 0; i < 5; ++i)
                {
                  const auto [r, g, b] = patches[i];
                  const auto expected = values.red[0]   ? r
                                        : values.red[1] ? g
                                                        : b;
                  _check (std::abs (image (i, 0, 0) - expected) < 2e-5);
                }
            }
        }
      for (auto basis : { model::rgb, model::xyz, model::bradford,
                          model::nonlinear, model::cat16 })
        {
          const auto identity
              = run (s{ .illuminant = lamp::pipeline, .adaptation = basis });
          for (int i = 0; i < 5; ++i)
            for (int c = 0; c < 3; ++c)
              _check (std::abs (identity (i, 0, c) - patches[i][c]) < 2e-5);
        }
      for (int version = 0; version < 3; ++version)
        {
          s settings{ .illuminant = lamp::pipeline,
                      .adaptation = model::rgb,
                      .saturation = { .4f, .4f, .4f },
                      .lightness = { -.2f, -.2f, -.2f },
                      .normalize_saturation = true,
                      .normalize_lightness = true,
                      .version = version };
          const auto image = run (settings);
          for (int i = 0; i < 5; ++i)
            for (int c = 0; c < 3; ++c)
              _check (std::abs (image (i, 0, c) - patches[i][c]) < 2e-5);
        }
    }
}

static void
_exposure ()
{
  constexpr instance_id id{ 3 };
  edit image;
  const exposure_facts facts{ .camera_bias = .5f, .highlight_bias = 1.5f };
  checker_result result{};
  const auto fit = [&] { return result.exposure (image, id, facts); };
  image.stack = { { { 1 }, exposure_settings{}, false },
                  { id, s{} },
                  { { 4 }, exposure_settings{} } };
  _check (fit () == std::unexpected (normalization_error::fit));
  result.levels = checker_levels{ .125, .5 };
  auto next = fit ();
  _check (next && next->ev == 1 && next->black == .125f);

  // a completely normalized chart must recover either version of the
  // original exposure slider, including the camera corrections
  result.levels = checker_levels{ 0, 1 };
  auto &prior = image.stack.front ();
  prior.enabled = true;
  for (bool legacy : { false, true })
    {
      const exposure_settings settings{ .ev = 1,
                                        .black = .125f,
                                        .compensate_bias = true,
                                        .gain_after_black = legacy };
      prior.params = settings;
      _check (fit () == settings);
    }
  prior.opacity = .5f;
  _check (fit () == std::unexpected (normalization_error::upstream));
  prior.blend_enabled = false;
  _check (fit ().has_value ());
  prior.params = exposure_settings{ .deflicker = true };
  _check (fit () == std::unexpected (normalization_error::upstream));
  prior.params = exposure_settings{};
  image.stack.insert (image.stack.begin (),
                      instance{ { 2 }, exposure_settings{} });
  _check (fit () == std::unexpected (normalization_error::upstream));
  image.stack = { { id, s{} } };
  for (auto invalid : { checker_levels{ -1, 0 }, checker_levels{ 0, 0x1p-19 },
                        checker_levels{ -2, 1 } })
    {
      result.levels = invalid;
      _check (fit () == std::unexpected (normalization_error::fit));
    }
}

static void
_checker (backend target)
{
  constexpr auto working = DT_COLORSPACE_LIN_REC2020;
  const auto &profile = working_profile (working);
  for (int index = 0; index < 5; ++index)
    {
      const auto &table = chart (index);
      checker_request request{ .chart = index };
      checker_reading reading{ request, {}, working };
      reading.input_from_xyz = matrix_of (profile.from_xyz);
      for (const auto &patch : table.patches)
        {
          cmsCIEXYZ xyz;
          cmsLab2XYZ (nullptr, &xyz, &patch.reference);
          const auto rgb = applied (matrix_of (profile.from_xyz),
                                    { { xyz.X, xyz.Y, xyz.Z } });
          reading.sums.push_back (
              { float (rgb.n[0]), float (rgb.n[1]), float (rgb.n[2]), 1 });
        }
      for (int i = 0; i < 8; ++i)
        {
          reading.request.strategy = i;
          auto result = solve_checker (reading, s{});
          _check (result.profile && result.output.maximum < .02
                  && result.input.maximum < .001
                  && result.balanced.maximum < .02);
          _check (result.levels && std::abs (result.levels->black) < 1e-5
                  && std::abs (result.levels->white - 1) < 1e-5);
          _roundtrip (*result.profile);
        }
      reading.request.validate = true;
      auto validation = solve_checker (reading, s{});
      _check (!validation.profile && validation.output.maximum < .001);
      // a different exposure and sample count per patch leave the profile
      // unchanged. the white patch alone sets its absolute exposure.
      constexpr std::array white{ 18u, 18u, 0u, 24u, 24u };
      auto uneven = reading;
      uneven.request.validate = false;
      for (size_t k = 0; k < uneven.sums.size (); ++k)
        {
          auto &sample = uneven.sums[k];
          sample[3] = k + 1;
          for (int j = 0; j < 3; ++j)
            sample[j] *= sample[3] * (k == white[index] ? .5f : .125f);
        }
      const auto dim = solve_checker (uneven, s{ .temperature = 3200 });
      _check (dim.levels && std::abs (dim.levels->white - .5) < 1e-5
              && dim.input.maximum < .001 && dim.output.maximum < .02);
      _check (
          dim.profile
          && dim.profile->temperature
                 == correlated_temperature (light (*dim.profile)).temperature);
      for (auto &sample : reading.sums)
        for (int j = 0; j < 3; ++j)
          sample[j] = .5f * sample[j] + .125f;
      const auto offset = solve_checker (reading, s{});
      _check (offset.levels && std::abs (offset.levels->black - .125) < 1e-5
              && std::abs (offset.levels->white - .625) < 1e-5
              && offset.output.mean > 1);
      std::ranges::fill (reading.sums, std::array{ 0.f, 0.f, 0.f, 1.f });
      _check (!solve_checker (reading, s{}).levels);
    }
  auto pixels = image_buffer::allocate (
      { -11, 5, 400, 300 }, { color_model::rgb, channel_role::alpha });
  for (int y = 5; y < 305; ++y)
    for (int x = -11; x < 389; ++x)
      {
        pixels (x, y, 0) = float (x + 11.5) / 400;
        pixels (x, y, 1) = float (y - 4.5) / 300;
        pixels (x, y, 2) = .25;
        pixels (x, y, 3) = 1;
      }
  device_stats stats{ target };
  device_chain chain (stats, memory_budget{ 1 << 24 }, {});
  const checker_request request{};
  auto reading
      = read_checker (chain, pixels, s{}, cases::context_of (pixels), request);
  for (size_t k = 0; k < reading.sums.size (); ++k)
    {
      const auto [x, y, b, n] = reading.sums[k];
      const auto [u, v] = chart (0).patches[k].center;
      _check (n > 0 && std::abs (x / n - (.1 + .8 * u)) < .002
              && std::abs (y / n - (.1 + .8 * v)) < .002 && b / n == .25);
    }
  const auto context = cases::context_of (pixels);
  for (int start : { -11, 189 })
    {
      const auto half = pixels.crop ({ start, 5, 200, 300 });
      const auto partial = read_checker (chain, half, s{}, context, request);
      for (size_t k = 0; k < reading.sums.size (); ++k)
        for (int c = 0; c < 4; ++c)
          _check (partial.sums[k][c]
                  == ((chart (0).patches[k].center.x < .5f) == (start == -11)
                          ? reading.sums[k][c]
                          : 0.f));
    }
  auto assigned = context;
  auto facts = *context.frame.facts;
  assigned.frame.facts = &facts;
  facts.encoding = DT_COLORSPACE_SRGB;
  facts.assigned.type = DT_COLORSPACE_LIN_REC2020;
  const auto chosen = read_checker (chain, pixels, s{}, assigned, request);
  _check (chosen.input_from_xyz.has_value ());
  const auto red = applied (*chosen.input_from_xyz,
                            { { .6734748178, .2790405552, -.0019327097 } });
  _check (std::abs (red.n[0] - 1) < 1e-5 && std::abs (red.n[1]) < 1e-5
          && std::abs (red.n[2]) < 1e-5);
  facts.assigned = {};
  facts.encoding = DT_COLORSPACE_LAB;
  facts.samples = color_model::lab;
  _check (
      !read_checker (chain, pixels, s{}, assigned, request).input_from_xyz);
  reading.sums[0][3] = 0;
  try
    {
      solve_checker (reading, s{});
    }
  catch (const std::invalid_argument &)
    {
      return;
    }
  _check (false);
}

int
main (int argc, char **argv)
{
  const auto target = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  _settings ();
  _mixer (target);
  _exposure ();
  _checker (target);
}
