/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/coverage.h"
#include "dt_hl_exposure_cpu.h"
#include "ops/exposure/settings.h"
#include "tests/unit/support/cases.h"
#include "tests/unit/support/host.h"

#include <stdexcept>

using namespace dt;

static cases::rgba
_pixel (const image_buffer &image, int x, int y)
{
  return { image (x, y, 0), image (x, y, 1), image (x, y, 2),
           image (x, y, 3) };
}

static bool
_rejects (auto call)
{
  try
    {
      call ();
    }
  catch (const std::invalid_argument &)
    {
      return true;
    }
  return false;
}

int
main ()
{
  constexpr auto r = cases::chart_region;
  constexpr pixel_rect bounds{ r.x, r.y, r.width, r.height };
  constexpr sample_grid grid{ .5, .25, -.25 };
  constexpr sample_format rgba{ color_model::rgb, channel_role::alpha };
  auto input = image_buffer::allocate (bounds, rgba, grid);
  for (int y = 0; y < r.height; ++y)
    for (int x = 0; x < r.width; ++x)
      for (int c = 0; c < 4; ++c)
        input (x + r.x, y + r.y, c) = cases::chart[y * r.width + x][c];

  const instance_id producer{ 3 };
  const mask_id shared{ 10 }, a{ 11 }, b{ 12 }, zero{ 13 }, inactive{ 14 };
  instance plus{ producer, exposure_settings{ 1 }, true, shared };
  const instance minus{ instance_id{ 9 }, exposure_settings{ -1 }, true,
                        shared };
  auto candidate = image_buffer::allocate (bounds, rgba, grid);
  if (dt_hl_exposure_cpu (input.raw (), 0.f, 2.f, candidate.raw ()))
    return 1;
  candidate (7, 13, 3) = .125f;
  const mask crossing{ producer,
                       threshold{ guide::candidate, channel::red, .5f }, .5f };
  coverage_planes planes;
  planes.emplace (shared,
                  cases::make_coverage (crossing, input, &candidate, planes));
  const auto &selection = planes.at (shared).value ();
  if (selection.grid () != grid || selection.bounds () != bounds
      || selection.channels () != 1
      || selection.format ().role != channel_role::coverage)
    return 2;

  auto first = cases::blend_scene (input, candidate, plus, planes);
  auto second_candidate = image_buffer::allocate (bounds, rgba, grid);
  if (dt_hl_exposure_cpu (first.raw (), 0.f, .5f, second_candidate.raw ()))
    return 3;
  const auto second
      = cases::blend_scene (first, second_candidate, minus, planes);
  for (const auto &sample : { cases::crossing, cases::below })
    {
      const int x = r.x + sample.index;
      if (selection (x, r.y) != sample.coverage
          || !cases::matches (_pixel (first, x, r.y), sample.first)
          || !cases::matches (_pixel (second, x, r.y), sample.second))
        return 4;
    }
  const mask from_input{ producer,
                         threshold{ guide::input, channel::red, .5f } };
  const auto direct = cases::make_coverage (from_input, input, nullptr, {});
  if ((*direct) (7, 13) != 0 || (*direct) (10, 13) != 1)
    return 5;
  if (!_rejects ([&] { cases::make_coverage (crossing, input, nullptr, {}); }))
    return 6;

  planes.emplace (
      a, cases::make_coverage ({ producer, .75f }, input, nullptr, {}));
  planes.emplace (
      b, cases::make_coverage ({ producer, .25f }, input, nullptr, {}));
  planes.emplace (
      zero, cases::make_coverage ({ producer, 0.f }, input, nullptr, {}));
  planes.emplace (inactive,
                  cases::make_coverage ({ producer, mask_group{}, .5f, true },
                                        input, nullptr, {}));
  if (planes.at (inactive) || !planes.at (zero))
    return 7;

  const auto difference =
      [&] (mask_id lhs, mask_id rhs, float opacity = 1.f, bool invert = false)
    {
      const mask_group group{ { lhs, DT_MASKS_COMBINE_REPLACE },
                              { rhs, DT_MASKS_COMBINE_DIFFERENCE } };
      return cases::make_coverage ({ producer, group, opacity, invert }, input,
                                   nullptr, planes)
          .value ();
    };
  if (difference (a, b) (7, 13) != .5625f
      || difference (b, a) (7, 13) != .0625f
      || difference (a, b, .5f, true) (7, 13) != .21875f)
    return 8;
  const mask_group product{ { a, DT_MASKS_COMBINE_REPLACE },
                            { inactive, DT_MASKS_COMBINE_PRODUCT } };
  if (cases::make_coverage ({ producer, product }, input, nullptr, planes)
          .value () (7, 13)
      != .75f)
    return 9;
  if (difference (inactive, a) (7, 13) != .75f
      || difference (zero, a) (7, 13) != 0)
    return 10;

  plus.coverage = inactive;
  plus.opacity = .5f;
  if (!cases::matches (
          _pixel (cases::blend_scene (input, candidate, plus, planes), 7, 13),
          cases::crossing.first))
    return 11;
  plus.coverage.reset ();
  if (!cases::matches (
          _pixel (cases::blend_scene (input, candidate, plus, {}), 7, 13),
          cases::crossing.first))
    return 12;
  plus.coverage = zero;
  if (_pixel (cases::blend_scene (input, candidate, plus, planes), 7, 13)
      != cases::chart[0])
    return 13;
  if (!_rejects ([&] { cases::blend_scene (input, candidate, plus, {}); }))
    return 14;
  plus.enabled = false;
  if (_pixel (cases::blend_scene (input, candidate, plus, {}), 7, 13)
      != cases::chart[0])
    return 15;

  const mask stored{ producer, asset_id{ { 42 } }, 1, true };
  if (!_rejects ([&] { cases::make_coverage (stored, input, nullptr, {}); })
      || !_rejects (
          [&] { cases::make_coverage (stored, input, nullptr, {}, &input); }))
    return 16;
  if (cases::make_coverage (stored, input, nullptr, {}, &selection)
          .value () (8, 13)
      != 1.f)
    return 17;
  const auto wrong_grid = image_buffer::allocate (bounds, selection.format ());
  if (!_rejects (
          [&]
            {
              cases::make_coverage (stored, input, nullptr, {}, &wrong_grid);
            }))
    return 18;

  plus.enabled = true;
  plus.coverage.reset ();
  plus.mode = dt_develop_blend_mode_t (0x1e);
  if (!_rejects ([&] { cases::blend_scene (input, candidate, plus, {}); }))
    return 19;
  plus.mode = static_cast<dt_develop_blend_mode_t> (DEVELOP_BLEND_REVERSE
                                                    | DEVELOP_BLEND_NORMAL2);
  plus.opacity = .25f;
  if (_pixel (cases::blend_scene (input, candidate, plus, {}), 7, 13)
      != cases::rgba{ .546875, -.4375, 3.5, .75 })
    return 20;
}
