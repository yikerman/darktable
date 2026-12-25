/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_events.h"
#include "tests/unit/support/edits.h"

using namespace dt;

int
main ()
{
  edit_events events;
  std::vector<int> calls;
  edit_events::subscription closed, added;
  auto first = events.subscribe (
      [&] (const edit_event &event)
        {
          if (auto live = std::get_if<live_edit> (&event))
            {
              calls.push_back (1);
              closed.reset ();
              added = events.subscribe ([&] (const edit_event &)
                                          { calls.push_back (5); });
              events.publish (saved_edit{ version_id{ 3 }, revision_id{ 8 } });
              calls.push_back (live->affected.front ().value);
            }
          else
            calls.push_back (4);
        });
  closed
      = events.subscribe ([&] (const edit_event &) { calls.push_back (-1); });
  auto last = events.subscribe (
      [&] (const edit_event &event)
        {
          if (auto saved = std::get_if<saved_edit> (&event))
            calls.push_back (saved->revision.value);
          else
            calls.push_back (3);
        });
  events.publish (
      live_edit{ session_id{ 7 }, cases::valid (), { instance_id{ 2 } } });
  if (calls != std::vector{ 1, 2, 3, 4, 8, 5 })
    return 1;

  first.reset ();
  last.reset ();
  added.reset ();
  auto failing = events.subscribe ([] (const edit_event &) { throw 1; });
  try
    {
      events.publish (catalog_change{ { version_id{ 3 } } });
      return 2;
    }
  catch (int)
    {
    }
  failing.reset ();
  auto final = events.subscribe (
      [&] (const edit_event &event)
        {
          calls.push_back (
              std::get<catalog_change> (event).versions.front ().value);
        });
  events.publish (catalog_change{ { version_id{ 6 } } });
  return calls == std::vector{ 1, 2, 3, 4, 8, 5, 6 } ? 0 : 3;
}
