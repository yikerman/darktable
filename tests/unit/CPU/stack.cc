/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/evaluate.h"
#include "runtime/point.h"
#include "tests/unit/support/cases.h"

#include <stdexcept>

using namespace dt;
using namespace dt::cases;

constexpr pixel_rect bounds{ 7, 13, 5, 3 };
constexpr mask_id shared{ 4 };

static prepared_render
_prepare (source_id source, bool contrast)
{
  edit value{};
  value.source = source;
  value.stack = { { instance_id{ 2 }, exposure{ 1 }, true, shared },
                  { instance_id{ 9 }, exposure{ -1 }, true, shared } };
  value.masks
      = { { shared,
            { instance_id{ 2 },
              threshold{ guide::candidate, channel::red, .5f }, .5f } } };
  if (contrast)
    value.stack.push_back (
        { instance_id{ 1 }, color_contrast{ .5f, 2, 1.25f, -3 } });
  render_options options{ bounds };
  options.plane = shared;
  const pinned_source original (std::array<std::uint8_t, 1>{ 5 });
  revision_resources resources;
  resources.originals.emplace (source, original);
  return prepare_render (capture_request (std::make_shared<const edit> (value),
                                          resources, options));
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
  render_input input{ original.id (),
                      image_buffer::allocate (
                          bounds, { color_model::rgb, channel_role::alpha }) };
  for (int i = 0; i < 15; ++i)
    for (int c = 0; c < 4; ++c)
      input.pixels (7 + i % 5, 13 + i / 5, c) = chart[i][c];

  const auto plan = _prepare (input.source, false);
  const auto image = evaluate_cpu (plan, input);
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

  const auto mixed = _prepare (input.source, true);
  const auto result = evaluate_cpu (mixed, input);
  const auto direct
      = lab_to_rgb (apply_color_contrast (
                        rgb_to_lab (image.pixels, DT_COLORSPACE_LIN_REC709),
                        { .5f, 2, 1.25f, -3 }),
                    DT_COLORSPACE_LIN_REC709);
  for (int i = 0; i < 15; ++i)
    if (!matches (_read (result.pixels, i), _read (direct, i)))
      return 4;
  // LittleCMS linear Rec.709 -> Lab -> linear Rec.709 on the 1.125 red patch
  constexpr rgba reference{ .712248385f, .130095482f, -.023717444f, .25f };
  const auto red = _read (result.pixels, 5);
  for (int c = 0; c < 3; ++c)
    if (!(std::abs (red[c] - reference[c]) < .000005f))
      return 5;
  if (red[3] != reference[3])
    return 6;

  std::optional<evaluated_image> published;
  try
    {
      published = evaluate_cpu (mixed, { source_id{}, input.pixels });
      return 7;
    }
  catch (const std::invalid_argument &)
    {
    }
  if (published
      || !matches (_read (evaluate_cpu (mixed, input).pixels, 5), red))
    return 8;
  if (_read (input.pixels, 0) != chart[0])
    return 9;
}
