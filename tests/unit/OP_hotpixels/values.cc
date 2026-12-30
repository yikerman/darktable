/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/hotpixels/process.h"
#include "runtime/cache.h"
#include "tests/unit/OP_demosaic/fixtures.h"

#include <cstdlib>
#include <iostream>
#include <source_location>

using namespace dt;
using dt::ops::hotpixels_settings;

static void
_check (bool ok, std::source_location at = std::source_location::current ())
{
  if (!ok)
    {
      std::cerr << at.file_name () << ':' << at.line () << '\n';
      std::exit (1);
    }
}

static bool
_equal (const image_buffer &a, const image_buffer &b)
{
  const auto box = a.bounds ();
  if (box != b.bounds ())
    return false;
  for (int y = box.y; y < box.y + box.height; ++y)
    for (int x = box.x; x < box.x + box.width; ++x)
      for (int c = 0; c < a.channels (); ++c)
        if (a (x, y, c) != b (x, y, c))
          return false;
  return true;
}

static void
_cache (const image_buffer &input, input_facts facts)
{
  facts.white = 1;
  const pinned_source source (std::array<std::uint8_t, 1>{ 17 });
  const decoded_image original{ source.id (), facts, input };
  const auto initial = initial_edit (original);
  _check (initial->stack.size () >= 2);
  constexpr instance_id id{ 42 };
  revision_resources resources;
  resources.originals.emplace (source.id (), source);
  const auto options = [&] (render_purpose purpose)
    {
      return render_options{ .region = { 0, 0, facts.active.width,
                                         facts.active.height },
                             .purpose = purpose };
    };
  const auto keys = [&] (hotpixels_settings p, bool enabled)
    {
      const auto edit
          = present (insert_default (*initial, { id, p, enabled }));
      const auto roundtrip = decode_edit (encode_edit (edit));
      _check (find_instance (*roundtrip, id)->params == operation_values (p));
      const auto key = [&] (render_purpose purpose)
        {
          return make_cache_key (
              *capture_request (roundtrip, resources, options (purpose)),
              original);
        };
      const auto preview = key (render_purpose::preview);
      const auto thumbnail = key (render_purpose::thumbnail);
      const auto export_file = key (render_purpose::export_file);
      _check (export_file == thumbnail);
      _check ((preview != thumbnail) == (enabled && p.preview_variant ()));
    };
  keys ({}, true);
  keys ({ .markfixed = true }, true);
  keys ({ .strength = 0, .markfixed = true }, true);
  keys ({ .markfixed = true }, false);
  _check (operation ("hotpixels").presets.empty ());
  _check (operation ("hotpixels").instances == instance_policy::single);
  const auto edit
      = present (insert_default (*initial, { id, hotpixels_settings{} }));
  _check (!insert_default (*edit, { { 43 }, hotpixels_settings{} }));
  const auto marked = present (insert_default (
      *initial, { id, hotpixels_settings{ .markfixed = true } }));
  const auto photo = [&] (const valid_edit &stack, render_purpose purpose)
    {
      return evaluate_photo (
                 capture_request (stack, resources, options (purpose)),
                 original)
          .pixels;
    };
  const auto repaired = photo (edit, render_purpose::preview);
  _check (!_equal (photo (marked, render_purpose::preview), repaired));
  _check (_equal (photo (marked, render_purpose::export_file), repaired));
  _check (_equal (photo (marked, render_purpose::thumbnail), repaired));
  auto invalid = operation_values (hotpixels_settings{ .threshold = 1.01f });
  _check (!valid_operation (invalid));
}

int
main (int argc, char **argv)
{
  const auto device = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  input_facts facts{};
  facts.decoder = image_decoder::bayer;
  facts.full = facts.active = { 3, 1, 42, 31 };
  facts.cfa = bayer_pattern{ { 0, 1, 1, 2 } };
  constexpr sample_format format{ color_model::none, channel_role::sensor };
  const auto make = [&] (float value)
    {
      auto input = image_buffer::allocate (facts.active, format);
      for (int y = facts.active.y; y < facts.active.y + facts.active.height;
           ++y)
        for (int x = facts.active.x; x < facts.active.x + facts.active.width;
             ++x)
          input (x, y) = value;
      return input;
    };
  const auto run = [&] (const image_buffer &input, hotpixels_settings p,
                        render_purpose purpose = render_purpose::preview,
                        std::optional<output_area> counted = {})
    {
      const operation_frame frame{ tag<space::input> (facts.active), 1,
                                   &facts };
      const auto window = tag<space::output> (input.bounds ());
      const operation_context context{ .frame = frame,
                                       .window = window,
                                       .working = DT_COLORSPACE_LIN_REC709,
                                       .purpose = purpose };
      const auto op = present (bind_operation (p));
      std::uint32_t count = 0;
      const auto result = run_device (
          device, memory_budget (SIZE_MAX), {},
          [&] (device_chain &chain)
            {
              count = ops::hotpixels_count (chain, input, p, context,
                                            counted.value_or (window));
              return apply_operation (chain, input, op, context);
            });
      _check (result.stats.target == device && result.stats.retry_code == 0);
      return std::pair{ result.pixels, count };
    };

  auto bayer = make (.025f);
  bayer (15, 9) = 1.f;
  bayer (17, 9) = .09f;
  bayer (25, 20) = bayer (27, 20) = .75f;
  bayer (4, 20) = 1;
  bayer (15, 18) = -.125f;
  auto [strict, strict_count] = run (bayer, {});
  _check (strict_count == 1 && strict (15, 9) == .09f);
  _check (strict (25, 20) == .75f && strict (27, 20) == .75f);
  _check (strict (4, 20) == 1 && strict (15, 18) == -.125f);
  const hotpixels_settings permissive{ .permissive = true };
  auto [loose, loose_count] = run (bayer, permissive);
  _check (loose_count == 3 && loose (15, 9) == .09f);
  _check (loose (25, 20) == .025f && loose (27, 20) == .025f);
  _check (run (bayer, permissive, render_purpose::preview,
               output_area{ 23, 18, 3, 5 })
              .second
          == 1);
  _check (run (bayer, { .threshold = 1 }).second == 0);
  _check (
      _equal (run (bayer, { .strength = 0, .markfixed = true }).first, bayer));

  const hotpixels_settings marking{ .markfixed = true, .permissive = true };
  auto [marked, mark_count] = run (bayer, marking);
  _check (mark_count == loose_count && marked (23, 9) == 1);
  _check (marked (24, 9) == .025f && marked (27, 9) == .025f);
  _check (marked (25, 20) == .75f && marked (27, 20) == .025f);
  for (auto kind : { render_purpose::export_file, render_purpose::thumbnail })
    _check (_equal (run (bayer, marking, kind).first, loose));

  constexpr output_area inner{ 20, 7, 10, 15 };
  const auto op = present (bind_operation (marking));
  const operation_frame frame{ tag<space::input> (facts.active), 1, &facts };
  const auto halo = op.needs (frame, inner);
  _check (halo == input_area{ 8, 5, 34, 19 });
  const auto cropped = run (bayer.crop (halo), marking).first;
  _check (_equal (cropped.crop (inner), marked.crop (inner)));

  _cache (bayer, facts);
  facts.decoder = image_decoder::monochrome;
  facts.cfa = {};
  auto mono = make (-.25f);
  mono (18, 11) = 2;
  mono (18, 8) = 2;
  const auto monochrome = run (mono, { .markfixed = true });
  _check (monochrome.second == 2 && monochrome.first (18, 11) == 0);
  _check (monochrome.first (17, 11) == 2 && monochrome.first (28, 11) == 2);
  _check (monochrome.first (29, 11) == -.25f
          && monochrome.first (18, 10) == -.25f);

  facts.decoder = image_decoder::xtrans;
  facts.xtrans = cases::fuji;
  auto xtrans = make (.01f);
  // green at (12,12) has its four nearest like-colored sites at
  // (13,12), (12,13), (13,13), (11,11) in the absolute pattern
  xtrans (12, 12) = 1;
  xtrans (13, 12) = .04f;
  xtrans (12, 13) = .06f;
  xtrans (13, 13) = .09f;
  xtrans (11, 11) = .1f;
  xtrans (12, 10) = .2f;
  const auto fuji = run (xtrans, { .markfixed = true });
  _check (fuji.first (12, 12) == .1f);
  _check (fuji.first (13, 12) == .04f && fuji.first (14, 12) == .01f
          && fuji.first (15, 12) == 1);
}
