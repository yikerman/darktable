/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/exposure/settings.h"
#include "session/edit_action.h"
#include "tests/unit/support/edits.h"
using namespace dt;

static bool
_activation ()
{
  using enum action_result;
  constexpr instance_id target{ 2 };
  edit image{};
  image.stack.push_back ({ target, exposure_settings{}, false });
  edit_session session (cases::valid (image));
  edit_events events;
  edit_actions actions (session, events);
  const auto id = session.id ();
  return actions.send (id, replace_settings{ target, exposure_settings{} })
             == unchanged
         && actions.send (id,
                          replace_settings{ target, exposure_settings{ 1 } })
                == changed
         && session.current ()->stack.front ().enabled
         && actions.send (id, undo{}) == changed
         && *session.current () == image
         && actions.send (id,
                          replace_settings{ .target = target,
                                            .params = exposure_settings{ 1 },
                                            .enable = activation::preserve })
                == changed
         && !session.current ()->stack.front ().enabled
         && actions.send (id,
                          replace_settings{ .target = target,
                                            .params = exposure_settings{ 1 },
                                            .enable = activation::always })
                == changed
         && session.current ()->stack.front ().enabled;
}

int
main ()
{
  if (!_activation ())
    return 8;
  constexpr instance_id a{ 31 }, b{ 12 };
  constexpr mask_id shared{ 2 };
  edit image{};
  image.stack = { { a, exposure_settings{}, true, shared },
                  { b, exposure_settings{}, true, shared } };
  image.masks
      = { { shared,
            { a, threshold{ guide::candidate, channel::red, .5f } } } };
  edit_session session (cases::valid (image)), reopened (cases::valid (image));
  const auto id = session.id ();
  edit_events events;
  edit_actions actions (session, events);
  std::vector<live_edit> received;
  auto watch
      = events.subscribe ([&] (const edit_event &e)
                            { received.push_back (std::get<live_edit> (e)); });
  using enum action_result;

  if (actions.send (reopened.id (), delete_instance{ b }) != rejected
      || actions.send (id, reorder{ b, a }) != rejected
      || actions.send (id, delete_instance{ a }) != rejected)
    return 1;
  const auto drag = actions.begin (id, a, exposure_field::ev).value ();
  if (actions.send (id, set_exposure{ b, exposure_field::ev, 5, drag })
          != rejected
      || actions.send (id, set_exposure{ a, exposure_field::black, .5f, drag })
             != rejected
      || !received.empty ())
    return 2;
  for (float ev : { 1.f, 2.f, 3.f })
    if (actions.send (id, set_exposure{ a, exposure_field::ev, ev, drag })
        != changed)
      return 3;
  if (actions.send (id, end_drag{ drag }) != changed
      || actions.send (id, end_drag{ drag }) != rejected
      || actions.send (id, set_exposure{ a, exposure_field::ev, 4, drag })
             != rejected
      || received.size () != 3
      || received.back ().affected != std::vector{ a })
    return 4;
  if (actions.send (id, undo{}) != changed || *session.current () != image
      || actions.send (id, undo{}) != rejected)
    return 5;
  if (actions.send (id, delete_instance{ b }) != changed
      || received.back ().affected != std::vector{ b }
      || actions.send (id, undo{}) != changed || *session.current () != image)
    return 6;

  bool queued_once = false, stable = true;
  auto change = events.subscribe (
      [&] (const edit_event &)
        {
          if (!queued_once)
            {
              queued_once = true;
              stable = actions.send (id,
                                     set_exposure{ b, exposure_field::ev, -1 })
                       == queued;
            }
        });
  auto observer = events.subscribe (
      [&] (const edit_event &e)
        { stable &= std::get<live_edit> (e).root == session.current (); });
  if (actions.send (id, set_exposure{ a, exposure_field::ev, 1 }) != changed
      || !stable || received.back ().affected != std::vector{ b }
      || session.current ()->stack[1].params.as<exposure_settings> ().ev != -1)
    return 7;
}
