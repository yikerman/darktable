/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/cacorrect/fit.h"
#include "ops/cacorrect/settings.h"
#include "session/edit_action.h"
#include "tests/unit/OP_crop/labels.h"
#include "tests/unit/UPGRADE/sample.h"

using namespace dt;
using namespace dt::ops;
using dt::cases::check;
using passes = cacorrect_settings::passes;

static void
_fit ()
{
  const ca_grid grid{ { 3, 5, 960, 960 } };
  std::vector<float> stats (12 * grid.size ()), shifts (4 * grid.size ());
  ca_fit fit;
  const ca_fit::field result (shifts.data (), grid.height, grid.width);
  const auto solve = [&]
    {
      return fit.fit (
          grid, ca_fit::statistics (stats.data (), grid.height, grid.width),
          result);
    };
  check (!solve ());
  // the median preserves a ramp in one axis even with one corrupt sample.
  // discard boundary weights where the reflected ramp turns around
  const auto slopes = [] (int x, int y)
    {
      return std::array{ .25f * (y - 4), -.125f * (x - 4), -.0625f * (y - 4),
                         .375f * (x - 4) };
    };
  for (int y = 0; y < 9; ++y)
    for (int x = 0; x < 9; ++x)
      for (int k = 0; k < 4; ++k)
        {
          if (x == 2 && y == 6)
            continue;
          const int i = 12 * (9 * y + x) + 3 * k;
          const float s = x == 6 && y == 2 ? 15.f : slopes (x, y)[k];
          stats[i] = x == 0 || x == 8 || y == 0 || y == 8 ? 1e12f : 256.f;
          stats[i + 1] = s;
          stats[i + 2] = 1;
        }
  check (solve ());
  for (int y = 0; y < 9; ++y)
    for (int x = 0; x < 9; ++x)
      for (int k = 0; k < 4; ++k)
        check (std::abs (result[y, x, k] - slopes (x, y)[k]) < 1e-5f);
}

static cacorrect_settings
_saved ()
{
  const std::filesystem::path dir = DT_FIXTURES;
  const auto image = decode_edit (cases::read_bytes (dir / "v1.edit"));
  const auto &row = cases::step<cacorrect_settings> (*image);
  const cacorrect_settings legacy{ passes::three, true, true };
  check (row.enabled && row.params.as<cacorrect_settings> () == legacy);
  check (*decode_edit (encode_edit (image)) == *image);

  const auto preset = decode_settings (cases::read_bytes (dir / "v1.preset"));
  check (preset == partial_settings{ legacy, { "iterations", "avoidshift" } });
  check (decode_settings (encode_settings (preset)) == preset);
  auto fresh = *image;
  cases::step<cacorrect_settings> (fresh).params = cacorrect_settings{};
  check (*checked (apply_preset (fresh, row.id, preset)) == *image);

  // a preset carries the fit used to interpret its selected settings
  for (const auto &key : preset.keys)
    {
      auto part = preset;
      part.keys = { key };
      const auto applied = checked (apply_preset (fresh, row.id, part));
      const auto &item = cases::step<cacorrect_settings> (*applied);
      const cacorrect_settings expected{ key == "iterations" ? passes::three
                                                             : passes::twice,
                                         key == "avoidshift", true };
      check (item.params.as<cacorrect_settings> () == expected);
      part.values = cacorrect_settings{};
      const auto saved = decode_settings (encode_settings (part));
      check (*checked (apply_preset (*applied, row.id, saved)) == fresh);
    }
  return row.params.as<cacorrect_settings> ();
}

static void
_edits (const decoded_image &image)
{
  constexpr instance_id id{ 42 };
  const auto &spec = operation ("cacorrect");
  check (spec.presets.empty () && spec.instances == instance_policy::single
         && spec.order == 5);
  const auto initial = present (
      insert_default (*initial_edit (image), { id, cacorrect_settings{} }));
  check (!insert_default (*initial, { { 43 }, cacorrect_settings{} }));
  edit_session session (initial);
  edit_events events;
  edit_actions actions (session, events);
  for (int i = 0; i < 5; ++i)
    for (bool avoid : { false, true })
      {
        const cacorrect_settings p{ passes (i), avoid };
        const auto op = present (bind_operation (p));
        check (spec.purpose_variant (op.settings, render_purpose::preview)
               == avoid);
        check (!spec.purpose_variant (op.settings, render_purpose::thumbnail));
        check (
            !spec.purpose_variant (op.settings, render_purpose::export_file));
        if (p == cacorrect_settings{})
          continue;
        check (actions.send (session.id (), replace_settings{ id, p })
               == action_result::changed);
        const auto restored = decode_edit (encode_edit (session.current ()));
        check (find_instance (*restored, id)->params.as<cacorrect_settings> ()
               == p);
        check (actions.send (session.id (), undo{}) == action_result::changed
               && session.current () == initial);
      }
  check (!valid_operation (cacorrect_settings{ passes (5) }));
}

int
main (int argc, char **argv)
{
  _fit ();
  const auto legacy = _saved ();
  const auto device = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  constexpr int w = 721, h = 689;
  const pixel_rect area{ 3, 5, w, h };
  input_facts facts{};
  facts.decoder = image_decoder::bayer;
  facts.full = facts.active = area;
  facts.cfa = bayer_pattern{ { 2, 1, 1, 0 } };
  facts.white = 1;
  constexpr sample_format format{ color_model::none, channel_role::sensor };
  auto input = image_buffer::allocate (area, format);
  _edits ({ pinned_source (std::array<std::uint8_t, 1>{ 17 }).id (), facts,
            input });
  const auto run = [&] (cacorrect_settings p,
                        render_purpose purpose = render_purpose::export_file)
    {
      auto context = cases::context_of (input);
      context.frame.facts = &facts;
      context.purpose = purpose;
      const auto op = present (bind_operation (p));
      const output_area tile{ 99, 101, 33, 17 };
      check (op.needs (context.frame, tile)
             == (facts.kind () == input_kind::bayer ? context.frame.bounds
                                                    : next (tile)));
      const auto result = run_operation (input, op, context, device,
                                         memory_budget (128 << 20));
      check (result.stats.target == device && !result.stats.retry_code);
      return result.pixels;
    };

  const auto scene = [] (double x, double y)
    { return float (.5 + .2 * std::sin (.37 * x) + .2 * std::cos (.33 * y)); };
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x)
      input (x + 3, y + 5) = -.25f;
  check (cases::same (input, run ({ passes::five, true }), 0));
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x)
      {
        const int shift = 1 - (x % 2 + y % 2);
        input (x + 3, y + 5) = scene (x + .8 * shift * (x - 360) / 360,
                                      y + .75 * shift * (y - 344) / 344);
      }
  const auto error = [&] (const image_buffer &image)
    {
      std::array<double, 2> sum{};
      for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
          {
            const float v = image (x + 3, y + 5);
            if (x % 2 != y % 2)
              check (v == input (x + 3, y + 5));
            else
              sum[x % 2] += std::abs (v - scene (x, y));
          }
      return sum;
    };
  const auto baseline = error (input);
  auto previous = input;
  for (int i = 0; i < 5; ++i)
    {
      const auto corrected = run ({ passes (i) });
      const auto restored = run ({ passes (i), true });
      check (!cases::same (previous, corrected, 0)
             && !cases::same (corrected, restored, 0));
      for (const auto &image : { corrected, restored })
        {
          const auto after = error (image);
          check (after[0] < baseline[0] && after[1] < baseline[1]);
        }
      // the Gaussian factors omit the first and last two rows and the final
      // two columns (cacorrect.c:1181-1195)
      for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
          if (y < 2 || y >= h - 2 || x >= w - 2)
            check (corrected (x + 3, y + 5) == restored (x + 3, y + 5));
      previous = corrected;
    }
  check (cases::same (
      run ({}), run ({ passes::twice, true }, render_purpose::preview), 0));
  const auto corrected = run ({ passes::twice, true });
  const auto original = input;
  // moving the active sensor and its CFA together changes no samples
  facts.cfa = bayer_pattern{ { 1, 2, 0, 1 } };
  facts.full.x = facts.active.x = 0;
  input = image_buffer::allocate (facts.active, format);
  for (int y = 5; y < 5 + h; ++y)
    for (int x = 0; x < w; ++x)
      input (x, y) = original (x + 3, y);
  const auto shifted = run ({ passes::twice, true });
  for (int y = 5; y < 5 + h; ++y)
    for (int x = 0; x < w; ++x)
      check (shifted (x, y) == corrected (x + 3, y));

  const cacorrect_settings current{ legacy.iterations, legacy.avoidshift };
  check (cases::same (run (legacy), run (current), 0));
  facts.active = { 88, 93, 512, 512 };
  input = input.crop (facts.active);
  check (!cases::same (run (legacy), run (current), 1e-4f));

  facts.fourth.emplace ();
  check (cases::same (input, run ({}), 0));
}
