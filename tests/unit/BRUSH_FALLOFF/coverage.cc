/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/edit_style.h"
#include "ops/retouch/tool.h"
#include "session/session_store.h"
#include "tests/unit/OP_crop/labels.h"
#include "tests/unit/UPGRADE/sample.h"
#include "tests/unit/support/profile.h"
#include "tests/unit/support/render.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <string_view>

using namespace dt;
using namespace dt::ops;
using cases::check;

namespace
{
constexpr pixel_rect frame{ 0, 0, 128, 128 };
constexpr mask_id old_line{ 1 }, group{ 2 }, path{ 3 }, new_line{ 4 };

void
_check_pixels (const image_buffer &pixels, bool mixed)
{
  const auto sample = [&] (int x, int y, float expected)
    {
      for (int c = 0; c < 3; ++c)
        check (std::abs (pixels (x, y, c) - expected) < 1e-5f);
      check (pixels (x, y, 3) == .375f);
    };
  // +1 EV on .25 gray and a half-opacity fill of 1. both brushes have
  // radius 16, a solid center of 8 and density .5 at the sampled column
  const auto row = [&] (int y, float fade)
    {
      sample (40, y, .375f);
      sample (40, y + 8, .375f);
      sample (40, y + 12, .25f + .125f * fade);
      sample (40, y + 16, .25f);
      // round caps keep the density at each end of the line
      sample (12, y, .25f + .0625f * fade);
      sample (68, y, .25f + .1875f * fade);
      sample (96, y, .4375f);
      sample (96, y + 12, .25f + .1875f * fade);
      sample (96, y + 16, .25f);
    };
  row (24, .25f);
  if (mixed)
    row (88, .5f);
  sample (96, 56, .5f);
  sample (96, 44, .3125f); // halfway across the closed path's border
}

void
_render (const valid_edit &image, const revision_resources &resources,
         backend device, bool mixed)
{
  auto input = image_buffer::allocate (
      frame, { color_model::rgb, channel_role::alpha });
  for (int y = 0; y < frame.height; ++y)
    for (int x = 0; x < frame.width; ++x)
      for (int c = 0; c < 4; ++c)
        input (x, y, c) = c == 3 ? .375f : .25f;
  const auto original = cases::rgb_original (image->source, input);
  const memory_budget budget (32u << 20);
  auto photo = prepare_photo (capture_request (image, resources, { frame }),
                              original);
  photo.plan.device = device;
  const auto [full, execution] = evaluate_photo (photo, budget);
  check (execution.target == device && !execution.retry_code);
  _check_pixels (full.pixels, mixed);

  constexpr pixel_rect part{ 11, 21, 102, 85 };
  tile_stats stats;
  const auto request = capture_request (
      image, resources,
      { .region = part, .purpose = render_purpose::export_file });
  const auto roi = evaluate_tiled (request, original, budget,
                                   { 31, 23, false, &stats, device });
  check (!stats.retry_code && stats.tiles > 1);
  if (device != backend::cpu)
    check (stats.device_tiles == stats.tiles);
  _check_pixels (roi.pixels, mixed);
  check (cases::same (roi.pixels, full.pixels.crop (part), 1e-5f));
}

void
_reject_kind (std::vector<std::uint8_t> bytes, std::uint8_t invalid)
{
  const auto tag
      = std::ranges::search (bytes, std::string_view ("stroke\0", 7));
  check (tag.end () != bytes.end ());
  *tag.end () = invalid;
  check (cases::rejects ([&] { decode_edit (bytes); }));
}
}

int
main (int argc, char **argv)
{
  const cases::profile paths;
  const auto device = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  const auto bytes = cases::read_bytes (std::filesystem::path (DT_FIXTURES)
                                        / "encoding-8.edit");
  _reject_kind (bytes, 2);
  const auto old = decode_edit (bytes);
  _reject_kind (encode_edit (old), 3);
  _reject_kind (bytes, 1); // a single knot cannot close a path
  auto invalid = *old;
  std::get<stroke> (invalid.masks.at (path).value).linear_falloff = true;
  check (!validate_order (invalid));

  const auto source = paths.output / "photo";
  cases::write_bytes (source, { 'a' });
  catalog_store store (paths.database);
  edit_events events;
  const auto version = import_source (store, events, source);
  auto doc = document_session::open (store, version);
  auto &editor = doc.editor;
  check (editor.apply (old) == edit_result::changed);
  _render (old, doc.resources, device, false);

  auto edited = *old;
  edited.stack.back ().name = "exposure";
  edited.stack.back ().name_edited = true;
  check (editor.apply (cases::valid (edited)) == edit_result::changed);
  check (doc.save (store, events));
  const auto earlier
      = document_session::open (store, version).editor.current ();
  check (*earlier == edited);
  _render (earlier, doc.resources, device, false);

  // keep the old shapes, then paint the same line and dot 64 samples lower
  auto mixed = *earlier;
  auto line = std::get<stroke> (mixed.masks.at (old_line).value);
  line.linear_falloff = true;
  for (auto &k : line.knots)
    k.point.y += .5f;
  mixed.masks.emplace (
      new_line, mask{ mixed.stack.back ().id, masks::brush{}.finish (line) });
  std::get<mask_group> (mixed.masks.at (group).value)
      .members.push_back ({ new_line, DT_MASKS_COMBINE_MAXIMUM });
  auto &repair = mixed.stack.front ().params;
  const auto values = repair.as<retouch_settings> ();
  retouch_template tip{ .kind = retouch_drawing::brush,
                        .tip = { .radius = .125,
                                 .hardness = .5,
                                 .pressure
                                 = masks::pressure_mode::opacity_absolute },
                        .values = values.strokes.front () };
  constexpr mask_point at{ 96.5f / 128, 88.5f / 128 };
  retouch_gesture dot (values, frame, tip, at);
  const auto held = dot.update (at, .5f);
  repair = dot.update (at, 0, true).value ();
  check (held == repair.as<retouch_settings> ());
  check (editor.apply (cases::valid (mixed)) == edit_result::changed);
  check (editor.undo () && *editor.current () == edited);
  check (editor.redo () && *editor.current () == mixed);
  check (doc.save (store, events));
  const auto reopened
      = document_session::open (store, version).editor.current ();
  check (*reopened == mixed);
  _render (reopened, doc.resources, device, true);

  save_style (store, "strokes", checked (detach (reopened)));
  const pinned_source other (std::array<std::uint8_t, 1>{ 'b' });
  revision_resources available;
  available.originals.emplace (other.id (), other);
  edit destination{};
  destination.source = other.id ();
  const auto copy = checked (
      append_fragment (destination, load_style (store, "strokes").fragment));
  _render (copy, available, device, true);

  auto updated = *reopened;
  auto &mask_line = std::get<stroke> (updated.masks.at (old_line).value);
  mask_line.knots.front ().density = .75f;
  auto touches = updated.stack.front ().params.as<retouch_settings> ();
  soften_stroke (touches.strokes.front (), 1.5f);
  updated.stack.front ().params = touches;
  check (editor.apply (cases::valid (updated)) == edit_result::changed);
  check (doc.save (store, events));
  const auto saved = document_session::open (store, version).editor.current ();
  check (*saved == updated && !mask_line.linear_falloff);
  const auto edited_dot = std::get<stroke> (touches.strokes.front ().shape);
  check (!edited_dot.linear_falloff
         && edited_dot.knots.front ().hardness == .25f);
  const partial_settings preset{ updated.stack.front ().params,
                                 { "strokes" } };
  check (decode_settings (encode_settings (preset)) == preset);
}
