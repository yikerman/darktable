/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/exposure/settings.h"
#include "runtime/frame_output.h"
#include "session/edit_action.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/render.h"

#include <cmath>
#include <cstdio>
#include <source_location>

using namespace dt;

static void
_check (bool ok, std::source_location at = std::source_location::current ())
{
  if (!ok)
    {
      std::fprintf (stderr, "mask range failed at %u\n", at.line ());
      std::abort ();
    }
}

int
main ()
{
  auto plane = image_buffer::allocate (
      { 5, 7, 2, 1 }, { color_model::none, channel_role::coverage });
  const auto pick = [&] (mask_channel c, float ev, float a, float b)
    {
      plane (5, 7) = a;
      plane (6, 7) = b;
      return pick_band (plane, c, plane.bounds (), ev).limits;
    };
  const auto close
      = [] (float a, float b) { return std::abs (a - b) < .000001f; };
  auto r = pick (mask_channel::red, 2, 2, 3);
  _check (close (r[0], 1.96f) && close (r[1], 2.04f) && close (r[2], 2.96f)
          && close (r[3], 3.04f));
  auto a = pick (mask_channel::lab_a, 1, -.75f, .75f);
  _check (close (a[0], -.77f) && close (a[3], .77f));
  auto b = pick (mask_channel::lab_b, 1, -2, 3);
  _check (b[0] == -1 && b[3] == 1);
  for (const auto c : { mask_channel::jz, mask_channel::cz })
    {
      auto j = pick (c, 1, .012f, .018f);
      _check (close (j[0], .0118f) && close (j[3], .0182f));
    }
  parametric p{ guide::input, mask_channel::red, { .1f, .2f, .3f, .4f } };
  _check (!p.show_output ());
  p.bands[1] = { r, true, true };
  _check (p.show_output ());
  p.view = range_view::input;
  _check (!p.show_output ());
  auto initial = p.bands;
  p.set_boost (2);
  _check (p.bands == initial);
  p.set_boost (1);
  _check (p.bands[1].limits[3] == 2 && p.bands[0] == initial[0]);
  p.bands[0].limits[2] = p.bands[0].limits[3]
      = std::numeric_limits<float>::max ();
  p.set_boost (3);
  _check (p.bands[0].limits[2] == std::numeric_limits<float>::max ());

  constexpr instance_id op{ 1 };
  constexpr mask_id child{ 11 }, group{ 12 };
  edit image{};
  image.stack = { { op, exposure_settings{ 1 }, true, group } };
  mask_group g{ { child, DT_MASKS_COMBINE_MAXIMUM } };
  g.note = "drawn/0";
  image.masks = { { group, { op, g } }, { child, { op, p } } };
  const auto original = cases::valid (image);
  edit_session session (original);
  edit_events events;
  edit_actions actions (session, events);
  auto changed = image.masks.at (group);
  changed.name = "sky";
  auto channel = image.masks.at (child);
  auto &value = std::get<parametric> (channel.value);
  value.view = range_view::both;
  value.set_boost (18);
  _check (
      actions.send (
          session.id (),
          set_masks{ op, group, { { group, changed }, { child, channel } } })
      == action_result::changed);
  const auto restored = decode_edit (encode_edit (session.current ()));
  _check (restored->masks.at (group) == changed
          && restored->masks.at (child) == channel);
  _check (actions.send (session.id (), undo{}) == action_result::changed
          && session.current () == original);
  _check (actions.send (session.id (), redo{}) == action_result::changed
          && *session.current () == *restored);
  for (float bad : { -1.f, 18.01f, NAN })
    {
      auto broken = image;
      std::get<parametric> (broken.masks.at (child).value).boost = bad;
      _check (!validate_order (broken));
    }
  auto broken = image;
  std::get<mask_group> (broken.masks.at (group).value).note.assign (64, 'a');
  _check (!validate_order (broken));
  std::get<mask_group> (broken.masks.at (group).value).note.assign (63, 'b');
  _check (validate_order (broken).has_value ());
  auto &band = std::get<parametric> (broken.masks.at (child).value);
  band.component = mask_channel::hz;
  _check (!validate_order (broken));
  band.boost = 0;
  band.view = range_view (3);
  _check (!validate_order (broken));

  const pinned_source source (std::array<std::uint8_t, 1>{ 42 });
  const pixel_rect bounds{ 0, 0, 4, 2 };
  auto input = image_buffer::allocate (
      bounds, { color_model::rgb, channel_role::alpha });
  for (int y = 0; y < 2; ++y)
    for (int x = 0; x < 4; ++x)
      for (int c = 0; c < 4; ++c)
        input (x, y, c) = c == 3 ? 1.f : x;
  auto decoded = cases::rgb_original (source.id (), input);
  image.source = source.id ();
  revision_resources resources;
  resources.originals.emplace (source.id (), source);
  auto &form = std::get<parametric> (image.masks.at (child).value);
  form = { guide::input, mask_channel::red, { 1.5f, 2, 2.5f, 3 } };
  form.set_boost (2);
  render_options options{ bounds };
  options.plane = group;
  auto evaluate = [&]
    {
      auto request
          = capture_request (cases::valid (image), resources, options);
      return evaluate_photo (request, decoded).plane.value ();
    };
  auto first = evaluate ();
  _check (first (1, 0) == 0 && first (2, 0) == 1 && first (3, 0) == 0);
  form.set_boost (5);
  form.view = range_view::both;
  std::get<mask_group> (image.masks.at (group).value).note.clear ();
  auto again = evaluate ();
  for (int x = 0; x < 4; ++x)
    _check (first (x, 0) == again (x, 0));
}
