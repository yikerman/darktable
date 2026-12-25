/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/exposure/settings.h"
#include "session/edit_session.h"
#include "tests/unit/support/edits.h"
using namespace dt;

int
main ()
{
  const instance_id target{ 3 };
  edit initial{};
  initial.stack = { { target, exposure_settings{}, true, mask_id{ 1 } } };
  initial.masks = { { mask_id{ 1 }, { target, .5f } } };
  edit_session session (cases::valid (initial));
  const auto a = session.current ();

  if (session.begin (instance_id{ 99 }))
    return 1;
  const auto drag = session.begin (target).value ();
  if (session.begin (target) || session.undo ()
      || session.apply (cases::valid (initial)) != edit_result::rejected)
    return 2;
  auto changed = initial;
  for (int i = 1; i <= 100; ++i)
    {
      cases::set (changed.stack.front ().params, &exposure_settings::ev,
                  i / 20.f);
      if (session.update (drag, cases::valid (changed)) != edit_result::changed
          || session.accepted () != a)
        return 3;
    }
  const auto b = session.current ();
  if (session.finish (drag) != edit_result::changed || session.current () != b)
    return 4;
  if (!session.undo () || session.undo () || session.current () != a)
    return 5;

  const auto cancel = session.begin (target).value ();
  if (session.update (drag, cases::valid (changed)) != edit_result::rejected)
    return 6;
  session.update (cancel, cases::valid (changed));
  if (session.cancel (cancel) != edit_result::changed
      || session.current () != a || session.undo ())
    return 7;
  const auto noop = session.begin (target).value ();
  session.update (noop, cases::valid (changed));
  session.update (noop, cases::valid (initial));
  if (session.finish (noop) != edit_result::unchanged || !session.redo ()
      || session.current () != b)
    return 8;

  session.undo ();
  auto branch = initial;
  branch.masks.at (mask_id{ 1 }).invert = true;
  if (session.apply (cases::valid (branch)) != edit_result::changed
      || session.redo () || *session.current () != branch)
    return 9;
  if (*a != initial || *b != changed
      || session.apply (cases::valid (branch)) != edit_result::unchanged)
    return 10;
  edit_session reopened (cases::valid (initial));
  if (!reopened.begin (target)
      || reopened.update (drag, cases::valid (changed))
             != edit_result::rejected)
    return 11;
}
