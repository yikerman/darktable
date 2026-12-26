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

  auto pair = image;
  pair.stack[1].mask_locked = true;
  pair.stack[1].opacity = .4f;
  pair.stack[1].mode = DEVELOP_BLEND_MULTIPLY;
  pair.stack[1].blend_ev = 2;
  auto copies = incoming;
  copies.stack.push_back ({ first, exposure_settings{ 3 } });
  const auto matching
      = checked (append_fragment (pair, cases::fragment (copies)));
  if (find_instance (*matching, second)->params != exposure_settings{ 3 })
    return 10;
  pair.stack[1].name = "sky";
  copies.stack.front ().name = "sky";
  const auto named
      = checked (append_fragment (pair, cases::fragment (copies)));
  if (find_instance (*named, second)->params != exposure_settings{ 2 })
    return 11;
  pair.stack.back ().params = exposure_settings{ 1 };
  edit other{};
  other.stack.push_back ({ first, defaults ("velvia") });
  const auto unrelated = cases::fragment (other);
  const auto replaced = checked (replace_operations (pair, unrelated));
  if (present (find_instance (*replaced, second)) != pair.stack.back ()
      || replaced->masks != pair.masks)
    return 12;

  incoming.stack.front ().name = "sky";
  const auto restored = checked (overwrite_operations (
      edit{}, cases::valid (pair), cases::fragment (incoming)));
  if (restored->stack.size () != 2 || restored->stack.front ().enabled
      || restored->stack.back ().name != "sky"
      || !restored->stack.back ().mask_locked
      || restored->stack.back ().coverage != child
      || restored->masks.size () != 1
      || restored->masks.at (child).producer != restored->stack.front ().id)
    return 13;
  const auto omitted = checked (
      overwrite_operations (edit{}, cases::valid (pair), unrelated));
  if (omitted->stack.back ().opacity != 1
      || omitted->stack.back ().params != exposure_settings{}
      || omitted->stack.back ().mode != DEVELOP_BLEND_NORMAL2
      || omitted->stack.back ().blend_ev != 0
      || !omitted->stack.back ().mask_locked
      || omitted->stack.back ().coverage != child)
    return 14;

  if (actions.send (id, set_blend{ first, .45f, DEVELOP_BLEND_ADD }) != changed
      || actions.send (id, replace_settings{ first, exposure_settings{ 1 } })
             != changed
      || session.current ()->masks != locked.masks
      || actions.send (id, set_mask_lock{ first, false }) != changed
      || actions.send (id, set_masks{ first, {} }) != changed)
    return 7;
}
