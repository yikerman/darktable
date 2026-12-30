/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/edit_presets.h"
#include "catalog/edit_style.h"
#include "codecs/input.h"
#include "ir/edit_codec.h"
#include "ops/channelmixerrgb/settings.h"
#include "ops/demosaic/settings.h"
#include "runtime/operation.h"
#include "runtime/tiles.h"
#include "tests/unit/RAW_LAYOUT/fixtures.h"
#include "tests/unit/UPGRADE/sample.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include "tests/unit/support/render.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <source_location>

using namespace dt;
using ops::raw_levels;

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
_near (double actual, double expected, double limit = 2e-6,
       std::source_location at = std::source_location::current ())
{
  if (!(std::abs (actual - expected) <= limit))
    std::fprintf (stderr, "actual %.9g, expected %.9g\n", actual, expected);
  _check (std::abs (actual - expected) <= limit, at);
}

static void
_geometry_and_levels (const std::filesystem::path &path, bool floating,
                      backend device)
{
  cases::write_sensor (path,
                       { input_kind::bayer, floating ? 32 : 16, floating });
  const auto source = present (pinned_source::read (path));
  const auto original = decode_source (source);
  const auto &facts = original.facts;
  const auto codes = cases::sensor_codes (original);
  const pixel_rect active{ 3, 1, 87, 81 };
  _check (facts.active == active && original.integer_mosaic () != floating);
  const std::array<float, 4> metadata
      = floating ? std::array{ .125f, .09375f, .0625f, .03125f }
                 : std::array{ 256.f, 192.f, 128.f, 64.f };
  const raw_levels edited
      = floating ? raw_levels{ { .16f, .2f, .24f, .28f }, .75f }
                 : raw_levels{ { 1400, 800, 1240, 1700 }, 3000 };
  const std::array<float, 4> gains{ 2.5f, 1.25f, 1.75f, 3.f };
  const operation_frame frame = original_frame (original);
  const pixel_rect inset{ 19, 14, 33, 27 };
  edit image = *initial_edit (original);
  auto invalid_white = edited;
  invalid_white.white = .125f;
  const memory_budget budget (32u << 20);
  for (const auto &setting :
       { std::optional<raw_levels>{}, std::optional{ edited },
         std::optional{ invalid_white } })
    {
      const rawprepare_settings settings{ gains, setting };
      image.stack[0].params = settings;
      const auto current = cases::valid (image);
      const auto reopened = decode_edit (encode_edit (current));
      _check (*reopened == *current);
      _check (camera_levels (reopened, frame) == gains);
      const auto bound = present (bind_operation (reopened->stack[0].params));
      _check (bound.geometry (frame).bounds == active);
      _check (bound.needs (frame, tag<space::output> (inset)) == inset);
      const auto run = [&] (pixel_rect window)
        {
          const auto result
              = run_operation (codes.crop (window), bound,
                               { .frame = frame,
                                 .window = tag<space::output> (window),
                                 .working = image.working },
                               device, budget);
          _check (result.stats.target == device && result.stats.retry_code == 0
                  && result.pixels.bounds () == window);
          return result.pixels;
        };
      const auto full = run (active);
      const auto part = run (inset);
      const auto &bases = setting ? edited.black : metadata;
      const double white = !setting            ? (floating ? 1 : 4160)
                           : setting == edited ? edited.white
                                               : 65535;
      bool below = false, above = false;
      for (int y = active.y; y < active.y + active.height; ++y)
        for (int x = active.x; x < active.x + active.width; ++x)
          {
            const int phase = (x % 2) + 2 * (y % 2);
            constexpr int cfa[]{ 2, 1, 1, 0 };
            const double sample
                = floating ? original.rgb () (x, y) : original.raw () (x, y);
            const double fraction
                = (sample - bases[phase]) / (white - bases[phase]);
            const double expected = gains[cfa[phase]] * fraction;
            below |= fraction < 0;
            above |= fraction > 1;
            _near (full (x, y), expected);
            if (x >= inset.x && x < inset.x + inset.width && y >= inset.y
                && y < inset.y + inset.height)
              _near (part (x, y), expected);
          }
      if (setting == edited)
        _check (below && above);
    }

  // changing the scene neutral cannot change the D65 normalization
  const std::array<double, 4> daylight{ .32902 / .31271, 1, .32902 / .35827,
                                        1 };
  auto other = facts;
  other.as_shot_neutral = { .5f, 1, .25f };
  for (int i = 0; i < 4; ++i)
    {
      _near (sensor_gains ({}, facts)[i], daylight[i]);
      _near (sensor_gains ({}, other)[i], daylight[i]);
    }
}

static void
_matrixless (const std::filesystem::path &path, bool neutral)
{
  constexpr std::array sample{ .25f, .5f, .375f };
  cases::write_sensor (
      path, { input_kind::bayer, 32, true },
      [&] (int x, int y) { return sample[2 - (x % 2) - (y % 2)]; },
      [neutral] (TIFF *t)
        {
          TIFFUnsetField (t, TIFFTAG_COLORMATRIX1);
          if (neutral)
            {
              const float light[]{ .5f, 1, .25f };
              TIFFSetField (t, TIFFTAG_ASSHOTNEUTRAL, 3, light);
            }
          else
            TIFFUnsetField (t, TIFFTAG_ASSHOTNEUTRAL);
        });
  const auto source = present (pinned_source::read (path));
  const auto original = decode_source (source);
  edit image = *initial_edit (original);
  _check (image.input.color == sensor_color::unknown);
  _check (std::ranges::none_of (
      image.stack, [] (const instance &item)
        { return item.params.is<ops::channelmixerrgb_settings> (); }));
  const auto defaults = neutral ? std::array{ 2.f, 1.f, 4.f, 1.f }
                                : std::array{ 1.f, 1.f, 1.f, 1.f };
  _check (image.stack[0].params.as<rawprepare_settings> ().reference_gains
          == defaults);
  image.stack = { cases::step<rawprepare_settings> (image),
                  cases::step<demosaic_settings> (image) };
  image.working = DT_COLORSPACE_LIN_REC709;
  _check (image.color.profile == DT_COLORSPACE_LIN_REC709);
  revision_resources resources;
  resources.originals.emplace (source.id (), source);
  for (const auto &gains : { defaults, std::array{ 3.f, 1.f, 2.5f, 1.f } })
    {
      image.stack[0].params = rawprepare_settings{ gains };
      const auto edit = decode_edit (encode_edit (cases::valid (image)));
      const auto request = capture_request (
          edit, resources, { photo_bounds (image, original) });
      const auto out = evaluate_photo (request, original).pixels;
      for (int c = 0; c < 3; ++c)
        _near (out (30, 30, c), double (sample[c]) * gains[c]);
    }
}

static void
_fourth_channel (const std::filesystem::path &path, backend device)
{
  cases::write_sensor (path, { input_kind::four_color });
  const auto original = decode_source (present (pinned_source::read (path)));
  const auto gains = sensor_gains ({}, original.facts);
  _check (original.facts.kind () == input_kind::four_color);
  const auto at_daylight = [] (int c)
    {
      return .31271 * cases::four_matrix[3 * c]
             + .32902 * cases::four_matrix[3 * c + 1]
             + .35827 * cases::four_matrix[3 * c + 2];
    };
  for (int i = 0; i < 4; ++i)
    _near (gains[i] * at_daylight (i), at_daylight (1));

  const std::array explicit_gains{ 1.5f, 2.f, 2.5f, 3.f };
  const auto settings = rawprepare_settings{ explicit_gains };
  const auto samples = cases::sensor_codes (original);
  const auto result = cases::on_sensor (settings, samples, original, device);
  constexpr std::array channels{ 2, 3, 1, 0 };
  constexpr std::array bases{ 256., 192., 128., 64. };
  for (int y : { 1, 2 })
    for (int x : { 3, 4 })
      {
        const int site = (x % 2) + 2 * (y % 2);
        _near (result (x, y), (samples (x, y) - bases[site])
                                  / (4160 - bases[site])
                                  * explicit_gains[channels[site]]);
      }
}

static void
_presets (const valid_edit &image, const std::filesystem::path &fixtures)
{
  const auto &spec = operation ("rawprepare");
  _check (spec.instances == instance_policy::single);
  constexpr std::array old_gains{ 2.f, 1.f, 1.5f, 1.f };
  constexpr std::array new_gains{ .5f, 2.f, 3.f, 1.f };
  constexpr raw_levels old_levels{ { 8, 16, 24, 32 }, 2048 };
  constexpr raw_levels new_levels{ { 16, 32, 48, 64 }, 4000 };
  const auto old_bytes = cases::read_bytes (fixtures / "v1.settings");
  const auto new_bytes = cases::read_bytes (fixtures / "v2.settings");
  const auto old = decode_settings (old_bytes);
  const auto current = decode_settings (new_bytes);
  _check (old.values == operation_values (rawprepare_settings{ old_gains })
          && old.keys == std::vector<std::string>{ "reference_gains" });
  _check (
      current.values
          == operation_values (rawprepare_settings{ new_gains, new_levels })
      && current.keys == std::vector<std::string>{ "levels" });
  const auto encoded = encode_settings (current);
  const auto restored = decode_settings (encoded);
  _check (restored.values == current.values && restored.keys == current.keys
          && encode_settings (restored) == encoded);
  const auto rewritten = decode_settings (encode_settings (old));
  _check (rewritten.values == old.values && rewritten.keys == old.keys);

  auto changed = *image;
  constexpr std::array borders{ 7, 3, 2, 2 };
  changed.stack[0].params
      = rawprepare_settings{ new_gains, old_levels, borders, true };
  const auto id = changed.stack[0].id;
  const auto with_old = checked (apply_preset (changed, id, old));
  _check (with_old->stack[0].params
          == operation_values (
              rawprepare_settings{ old_gains, old_levels, borders, true }));
  const auto with_new = checked (apply_preset (*with_old, id, current));
  _check (with_new->stack[0].params
          == operation_values (
              rawprepare_settings{ old_gains, new_levels, borders, true }));
  const auto passthrough = builtin_preset (spec, spec.presets.front ());
  const auto full = checked (apply_preset (*with_new, id, passthrough));
  _check (full->stack[0].params
          == operation_values (rawprepare_settings{
              old_gains, raw_levels{}, std::array{ 0, 0, 0, 0 } }));
}

int
main (int argc, char **argv)
{
  cases::profile paths;
  const auto device = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  const std::filesystem::path fixtures = DT_FIXTURES;
  const auto old = decode_edit (cases::read_bytes (fixtures / "v1.edit"));
  const rawprepare_settings legacy{ std::array{ 2.f, 1.f, 1.5f, 1.f } };
  _check (old->stack[0].params == operation_values (legacy));
  _check (*decode_edit (encode_edit (old)) == *old);
  _presets (old, fixtures);

  auto bad = operation_values (legacy);
  for (const auto &levels : { std::vector{ 1.f, 2.f, 3.f, 100.f },
                              std::vector{ 0.f, -1.f, 0.f, 0.f, 100.f },
                              std::vector{ 65535.f, 0.f, 0.f, 0.f, 65535.f },
                              std::vector{ 0.f, 0.f, 0.f, 0.f, 1e-30f } })
    {
      bad.fields.at ("levels") = levels;
      _check (!valid_operation (bad));
    }
  _geometry_and_levels (paths.home / "integer.dng", false, device);
  _geometry_and_levels (paths.home / "float.dng", true, device);
  _matrixless (paths.home / "recorded.dng", true);
  _matrixless (paths.home / "unrecorded.dng", false);
  _fourth_channel (paths.home / "fourth.dng", device);
}
