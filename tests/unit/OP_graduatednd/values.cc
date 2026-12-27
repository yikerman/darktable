/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/graduatednd/settings.h"
#include "session/edit_action.h"
#include "tests/unit/OP_crop/labels.h"

#include <numeric>

using namespace dt;
using namespace dt::cases;
using ops::graduatednd_settings;

namespace
{
constexpr std::array<float, 4> gray{ .25f, .25f, .25f, .375f };
constexpr std::array<float, 4> extended{ -.125f, 1.f, 2.f, .75f };

void
_check_field (backend target, pixel_rect bounds, double scale,
              const graduatednd_settings &p, std::array<double, 3> tint,
              const std::array<float, 4> &sample)
{
  const auto values = operation_values (p);
  const sample_grid grid{ scale, 137, -29 };
  auto input = image_buffer::allocate (
      bounds, { color_model::rgb, channel_role::alpha }, grid);
  for (int v = bounds.y; v < bounds.y + bounds.height; ++v)
    for (int u = bounds.x; u < bounds.x + bounds.width; ++u)
      for (int c = 0; c < 4; ++c)
        input (u, v, c) = sample[c];

  const pixel_rect window{ bounds.x + 17, bounds.y + 11, 23, 19 };
  const memory_budget budget (1 << 22);
  const auto out = apply (values, input, target, budget);
  const auto tile
      = apply (values, input.crop (window), target, budget, bounds);
  check (out.stats.target == target && tile.stats.target == target);
  check (tile.pixels.bounds () == window && tile.pixels.grid () == grid);
  check (needs (values, bounds, window) == window);
  check (same (tile.pixels, out.pixels.crop (window), 0));

  const double a = p.rotation * std::numbers::pi / 180;
  const double sin = std::sin (a), cos = std::cos (a);
  const double h = bounds.height, w = bounds.width;
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x)
      {
        const double u = ((x + .5) / scale - .5) / (w / scale);
        const double v = ((y + .5) / scale - .5) / (h / scale);
        const double dist
            = (sin * (2 * u - 1) - cos * (2 * v - 1) + .02 * p.offset - 1)
              / (std::sqrt (1 + (w / h) * (w / h))
                 * (1 - .9 * p.hardness / 100));
        const double exponent
            = std::abs (p.density)
              * std::clamp (.5 + (p.density > 0 ? dist : -dist), 0., 1.);
        const double power = std::exp2 (exponent);
        for (int c = 0; c < 3; ++c)
          {
            const double factor = p.density > 0
                                      ? tint[c] + (1 - tint[c]) * power
                                      : 1 - tint[c] + tint[c] * power;
            const double wanted
                = p.density > 0 ? sample[c] / factor : sample[c] * factor;
            const auto value = out.pixels (bounds.x + x, bounds.y + y, c);
            check (std::abs (value - wanted)
                   <= 2e-5 * std::max (1., std::abs (wanted)));
          }
        check (out.pixels (bounds.x + x, bounds.y + y, 3) == sample[3]);
      }
}

void
_check_edit ()
{
  constexpr instance_id id{ 1 };
  const labels photo (73, 47);
  const auto initial
      = valid (photo.photo ({ { id, graduatednd_settings{} } }));
  const auto &spec = operation ("graduatednd");
  check (spec.version () == 1 && spec.presets.size () == 13);
  const auto preset = std::ranges::find (
      spec.presets, std::string_view ("tinted | brown ND4 (soft)"),
      &operation_preset::label);
  check (preset != spec.presets.end ());
  const auto expected
      = operation_values (graduatednd_settings{ 2, 0, 0, 50, .082927f, .25f });
  check (preset->fields == expected.fields);
  edit_session session (initial);
  edit_events events;
  edit_actions actions (session, events);
  check (actions.send (session.id (), replace_settings{ id, expected })
         == action_result::changed);
  check (session.revisions ().size () == 2);
  const auto saved = session.current ();
  check (*decode_edit (encode_edit (saved)) == *saved);
  check (actions.send (session.id (), undo{}) == action_result::changed
         && session.current () == initial);
  check (actions.send (session.id (), redo{}) == action_result::changed
         && session.current () == saved);
  auto bad = expected;
  bad.fields.at ("hardness") = 101.f;
  check (!valid_operation (bad));
  bad = expected;
  bad.fields.at ("offset") = std::numeric_limits<float>::infinity ();
  check (!valid_operation (bad));

  auto half = *saved;
  constexpr mask_id mid{ 1 };
  half.masks.emplace (mid, mask{ id, .5f });
  half.stack.front ().coverage = mid;
  const auto opaque = photo.render (*saved).pixels;
  const auto blend = photo.render (half).pixels;
  for (int c = 0; c < 4; ++c)
    check (std::abs (blend (3, 5, c)
                     - std::midpoint (photo.image.rgb () (3, 5, c),
                                      opaque (3, 5, c)))
           < 1e-4f);
}
}

int
main (int argc, char **argv)
{
  const auto target = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  _check_field (target, { -137, 353, 112, 64 }, 1, { 3, 0, 38, 42 },
                { .5, .5, .5 }, gray);
  _check_field (target, { 415, -61, 56, 32 }, .5, { 3, 0, 38, 42 },
                { .5, .5, .5 }, gray);
  _check_field (target, { 30, 50, 56, 80 }, 2, { -8, 100, -115, 65, .5f, .5f },
                { .25, .75, .75 }, extended);
  _check_field (target, { 1, 2, 43, 37 }, 1, { 8, 75, 90, 63, 0, 1 },
                { 1, 0, 0 }, extended);
  _check_field (target, { 1, 2, 43, 37 }, 1, { 0, 100, 180, -17, 1, 1 },
                { 1, 0, 0 }, extended);
  _check_edit ();
}
