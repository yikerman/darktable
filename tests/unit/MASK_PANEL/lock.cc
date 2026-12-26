/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/exposure/settings.h"
#include "session/edit_action.h"
#include "tests/unit/support/edits.h"

using namespace dt;

int
main ()
{
  constexpr instance_id first{ 11 }, second{ 12 };
  constexpr mask_id child{ 4 }, group{ 9 };
  edit image{};
  image.stack = { { first, exposure_settings{}, false, group },
                  { second, exposure_settings{}, true, child } };
  image.masks
      = { { child, { first, ellipse{ { .5f, .5f }, .1f, .2f } } },
          { group,
            { first, mask_group{ { child, DT_MASKS_COMBINE_MAXIMUM } } } } };
  image.masks.at (group).refine.feather = 4;
  edit_session session (cases::valid (image));
  edit_events events;
  edit_actions actions (session, events);
  const auto id = session.id ();
  using enum action_result;

  if (actions.send (id, set_mask_lock{ first, true }) != changed)
    return 1;
  auto locked = image;
  locked.stack.front ().mask_locked = true;
  if (*session.current () != locked
      || *decode_edit (encode_edit (session.current ())) != locked)
    return 2;
  if (actions.send (id, set_masks{ first, {} }) != rejected
      || actions.send (
             id, set_masks{ first, group, { { child, { first, .7f } } } })
             != rejected
      || session.revisions ().size () != 2)
    return 3;
  if (actions.send (id, undo{}) != changed || *session.current () != image
      || actions.send (id, redo{}) != changed || *session.current () != locked)
    return 4;

  auto shared = locked.masks.at (child);
  std::get<ellipse> (shared.value).center.x = .75f;
  if (actions.send (id, set_masks{ second, child, { { child, shared } } })
          != changed
      || session.current ()->masks.at (child) != shared)
    return 8;
  shared.refine.blur = 1;
  if (actions.send (id, set_masks{ second, child, { { child, shared } } })
          != rejected
      || actions.send (id, undo{}) != changed || *session.current () != locked)
    return 9;

  edit incoming{};
  incoming.stack = { { second,
                       exposure_settings{ 2 },
                       true,
                       child,
                       .625f,
                       DEVELOP_BLEND_ADD,
                       {},
                       .25f } };
  incoming.masks = { { child, { second, .3f } } };
  const auto style = cases::fragment (incoming);
  for (const auto mode : { append_fragment, replace_operations })
    {
      const auto result = checked (mode (locked, style));
      const auto &dest = present (find_instance (*result, first));
      if (!dest.mask_locked || dest.coverage != group
          || result->masks != locked.masks || !dest.enabled
          || dest.opacity != .625f || dest.mode != DEVELOP_BLEND_ADD
          || dest.blend_ev != .25f || dest.params != exposure_settings{ 2 })
        return 5;
      const auto received = checked (mode (edit{}, cases::fragment (locked)));
      if (received->stack.front ().mask_locked
          || !received->stack.front ().coverage)
        return 6;
    }

  if (actions.send (id, set_blend{ first, .45f, DEVELOP_BLEND_ADD }) != changed
      || actions.send (id, replace_settings{ first, exposure_settings{ 1 } })
             != changed
      || session.current ()->masks != locked.masks
      || actions.send (id, set_mask_lock{ first, false }) != changed
      || actions.send (id, set_masks{ first, {} }) != changed)
    return 7;
}
