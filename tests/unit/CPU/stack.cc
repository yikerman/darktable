/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/colorize/settings.h"
#include "ops/exposure/settings.h"
#include "runtime/point.h"
#include "tests/unit/support/cases.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/host.h"
#include "tests/unit/support/operations.h"
#include "tests/unit/support/render.h"

#include <stdexcept>

using namespace dt;
using namespace dt::cases;

constexpr pixel_rect bounds{ 7, 13, 5, 3 };
constexpr mask_id shared{ 4 };

static request_ptr
_request (source_id source, bool tint)
{
  edit value{};
  value.source = source;
  value.stack
      = { { instance_id{ 2 }, exposure_settings{ 1 }, true, shared },
          { instance_id{ 9 }, exposure_settings{ -1 }, true, shared } };
  value.masks
      = { { shared,
            { instance_id{ 2 },
              threshold{ guide::candidate, channel::red, .5f }, .5f } } };
  if (tint)
    value.stack.push_back ({ instance_id{ 1 }, ops::colorize_settings{} });
  render_options options{ bounds };
  options.plane = shared;
  const pinned_source original (std::array<std::uint8_t, 1>{ 5 });
  revision_resources resources;
  resources.originals.emplace (source, original);
  return capture_request (cases::valid (value), resources, options);
}

static rgba
_read (const image_buffer &image, int index)
{
  rgba p;
  for (int c = 0; c < 4; ++c)
    p[c] = image (7 + index % 5, 13 + index / 5, c);
  return p;
}

int
main ()
{
  const pinned_source original (std::array<std::uint8_t, 1>{ 5 });
  auto pixels = image_buffer::allocate (
      bounds, { color_model::rgb, channel_role::alpha });
  for (int i = 0; i < 15; ++i)
    for (int c = 0; c < 4; ++c)
      pixels (7 + i % 5, 13 + i / 5, c) = chart[i][c];
  const auto input = rgb_original (original.id (), pixels);

  const auto image = evaluate_photo (_request (input.source, false), input);
  if (!image.plane || !matches (_read (image.pixels, 0), crossing.second)
      || !matches (_read (image.pixels, 1), below.second))
    return 1;
  for (int i = 0; i < 15; ++i)
    {
      const bool selected = chart[i][0] >= .25f;
      if ((*image.plane) (7 + i % 5, 13 + i / 5) != (selected ? .5f : 0.f))
        return 2;
      auto expected = chart[i];
      if (selected)
        for (int c = 0; c < 3; ++c)
          expected[c] *= 1.125f;
      if (!matches (_read (image.pixels, i), expected))
        return 3;
    }

  const auto mixed = _request (input.source, true);
  const auto result = evaluate_photo (mixed, input);
  const auto lab = cases::rgb_to_lab (image.pixels, DT_COLORSPACE_LIN_REC709);
  const auto direct = cases::lab_to_rgb (
      apply (ops::colorize_settings{}, lab, backend::cpu, memory_budget (4096))
          .pixels,
      DT_COLORSPACE_LIN_REC709);
  for (int i = 0; i < 15; ++i)
    if (!matches (_read (result.pixels, i), _read (direct, i)))
      return 4;
  const auto red = _read (result.pixels, 5);
  if (red[3] != .25f || red == _read (image.pixels, 5))
    return 5;

  try
    {
      evaluate_photo (mixed, rgb_original (source_id{}, pixels));
      return 6;
    }
  catch (const std::invalid_argument &)
    {
    }
  if (_read (pixels, 0) != chart[0])
    return 7;
}
