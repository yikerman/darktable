/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/input.h"
#include "ir/edit_codec.h"
#include "ops/exposure/edit.h"
#include "runtime/photo.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/UPGRADE/sample.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/operations.h"
#include "tests/unit/support/profile.h"

#include <algorithm>
#include <cmath>
#include <source_location>

using namespace dt;

static void
_check (bool ok, std::source_location at = std::source_location::current ())
{
  if (!ok)
    throw std::runtime_error ("exposure failed at line "
                              + std::to_string (at.line ()));
}

static bool
_near (float actual, double expected)
{
  return std::abs (actual - expected) <= 1e-6 * (1 + std::abs (expected));
}

static void
_saved ()
{
  const auto image = decode_edit (
      cases::read_bytes (std::filesystem::path (DT_FIXTURES) / "v1.edit"));
  const auto manual = image->stack.at (2).params.as<exposure_settings> ();
  const auto automatic = image->stack.at (3).params.as<exposure_settings> ();
  _check (manual
          == exposure_settings{ 1, .125f, false, 33, -1, true, true, true });
  _check (automatic
          == exposure_settings{ 2, -.25f, true, 75, -2, false, false, true });
  _check (*decode_edit (encode_edit (image)) == *image);
  _check (_near (resolve_exposure (manual, { 1, 2, true }).scale, 2 / .375));
  _check (resolve_exposure (automatic, { 1, 2, true }, -2).scale == .25f);
}

static void
_fields ()
{
  const auto &spec = operation ("exposure");
  _check (preset ("exposure", spec.presets.front ())
          == exposure_settings{ .deflicker = true,
                                .compensate_highlights = false });
  using enum exposure_field;
  const exposure_facts facts{ 1, 2, true };
  exposure_settings p{ .ev = 2, .black = .125f, .compensate_bias = true };
  _check (resolve_exposure (p, facts).black == .125f - .01f);
  p = change_exposure (p, deflicker, 1, facts).value ();
  p = change_exposure (p, black, .75f, facts).value ();
  _check (p.ev == 2 && p.black == .75f && valid_operation (p));
  p = change_exposure (p, target, 10, facts).value ();
  _check (p.ev == 2 && p.black == .75f);
  const auto clipped = resolve_exposure (p, facts, 10);
  _check (_near (clipped.scale, 100)
          && _near (clipped.black, 1. / 1024 - .01));
  p = change_exposure (p, deflicker, 0, facts).value ();
  _check (p.ev == 2 && p.black == .125f - .01f);
  p = change_exposure (p, black, .75f, { 3, 0, true }).value ();
  _check (p.ev == 2 && p.black == .75f && valid_operation (p));
  const auto under = resolve_exposure (p, { 3, 0, true });
  _check (_near (under.scale, .8));
}

static void
_manual ()
{
  constexpr pixel_rect region{ -11, 7, 5, 3 };
  auto input = image_buffer::allocate (
      region, { color_model::rgb, channel_role::alpha });
  auto context = cases::context_of (input);
  input_facts facts{};
  facts.camera_bias = 2;
  facts.highlight_bias = 1;
  context.frame.facts = &facts;
  for (int i = 0; i < 15; ++i)
    for (int c = 0; c < 4; ++c)
      input (region.x + i % 5, region.y + i / 5, c) = cases::chart[i][c];
  // two stops in the edit, one stop withheld and two dialed in at capture
  const exposure_settings p{ .ev = 2,
                             .black = .125f,
                             .compensate_bias = true };
  const auto op = present (bind_operation (p));
  const auto levels = op.saturation (context.frame, { 2, 1, 3, 1 });
  _check (_near (levels[0], 16. / 3) && _near (levels[1], 8. / 3)
          && _near (levels[2], 8) && levels[3] == 1);
  const auto output
      = run_operation (input, op, context, backend::cpu, memory_budget (4096))
            .pixels;
  for (int i = 0; i < 15; ++i)
    for (int c = 0; c < 4; ++c)
      {
        const float v = cases::chart[i][c];
        const float actual = output (region.x + i % 5, region.y + i / 5, c);
        _check (c == 3 ? actual == v : _near (actual, (v - .125) / .375));
      }
}

static void
_meter (const cases::profile &paths)
{
  const auto file = paths.home / "steps.dng";
  cases::write_bayer (file);
  const auto source = pinned_source::read (file).value ();
  auto decoded = decode_source (source);
  decoded.facts.camera_bias = -2;
  decoded.facts.highlight_bias = 1;
  auto image = *initial_edit (decoded);
  revision_resources resources;
  resources.originals.emplace (decoded.source, source);
  const auto region = photo_bounds (image, decoded);
  const auto render = [&] (pixel_rect area)
    {
      return prepare_photo (
          capture_request (cases::valid (image), resources, { area }),
          decoded);
    };
  const auto found
      = std::ranges::find_if (image.stack, [] (const instance &i)
                                { return i.params.is<exposure_settings> (); });
  _check (found != image.stack.end ());
  image.stack.erase (found + 1, image.stack.end ());
  auto &item = image.stack.back ();
  _check (item.params.as<exposure_settings> ().ev == .95f);
  item.params = exposure_settings{};
  item.enabled = false;
  const auto reference = render (region);
  _check (!reference.plan.stages.back ().histogram);
  const auto input = evaluate_photo (reference).pixels.pixels;
  item.enabled = true;
  image.stack.push_back (
      { instance_id{ 20 },
        exposure_settings{ .compensate_highlights = false } });
  auto &meter = image.stack.at (image.stack.size () - 2);
  // the sixth of 15 active codes is 202, the seventh 204. the rotated
  // corners of the sensor have different distributions
  for (const auto &[percentile, code] :
       { std::pair{ 40.f, 202 },
         std::pair{ std::nextafter (40.f, 100.f), 204 }, std::pair{ 0.f, 65 },
         std::pair{ 100.f, 1023 } })
    {
      const exposure_settings automatic{ 3,  -.125f, true, percentile,
                                         -2, true,   true };
      meter.params = automatic;
      const double white = 4. * (code - 64) / 959.;
      const double gain = 1. / (white + .125);
      for (const auto area :
           { pixel_rect{ 0, 0, 2, 2 }, pixel_rect{ 1, 3, 2, 2 } })
        {
          const auto photo = render (area);
          const auto &stage = photo.plan.stages.back ();
          const auto &last = stage.steps.back ();
          const auto &step = stage.steps[stage.steps.size () - 2];
          _check (_near (
              step.op.settings.as<exposure_settings> ().measured.value (),
              -std::log2 (white)));
          _check (stage.histogram && !step.op.histogram ()
                  && stage.image->stack.at (step.index).params == automatic);
          const auto result = evaluate_photo (photo).pixels.pixels;
          _check (result.bounds () == area);
          for (int c = 0; c < 4; ++c)
            {
              _check (_near (last.saturation[c],
                             step.saturation[c] * (c == 3 ? 1 : gain)));
              for (int y = area.y; y < area.y + area.height; ++y)
                for (int x = area.x; x < area.x + area.width; ++x)
                  {
                    const auto v = input (x, y, c);
                    _check (_near (result (x, y, c),
                                   c == 3 ? v : (v + .125) * gain));
                  }
            }
        }
    }

  // two meters share the same original but adjust different percentiles
  meter.params = exposure_settings{ .deflicker = true,
                                    .percentile = 100,
                                    .target = -1 };
  image.stack.back ().params
      = exposure_settings{ .deflicker = true, .percentile = 40, .target = -2 };
  image.stack.push_back (
      { instance_id{ 21 },
        exposure_settings{ .compensate_highlights = false } });
  const auto both = render (region);
  const auto &steps = both.plan.stages.back ().steps;
  const auto &first = steps.at (steps.size () - 3);
  _check (first.op.settings.as<exposure_settings> ().measured == -1);
  for (int c = 0; c < 3; ++c)
    _check (_near (steps.back ().saturation[c],
                   first.saturation[c] * 959. / (8 * 138)));
}

int
main ()
{
  const cases::profile paths;
  _saved ();
  _fields ();
  _manual ();
  _meter (paths);
}
