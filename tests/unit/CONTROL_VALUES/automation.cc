/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/automation/handlers.h"
#include "tests/unit/COLOR_BOUNDARY/check.h"
#include "tests/unit/support/edits.h"

using namespace dt;
using automation::record;
using cases::check;

int
main ()
{
  constexpr instance_id target{ 7 };
  edit image{};
  image.stack.push_back ({ target, exposure_settings{}, false });
  edit_session session (cases::valid (image));
  edit_events events;
  edit_actions actions (session, events);
  const auto read = [&] { return session.current ()->stack.front (); };
  const auto apply = [&] (record change)
    {
      change.emplace ("instance", target.value);
      automation::change (session, actions, { change });
    };
  apply ({ { "fields", record{ { "ev", 1. } } } });
  check (!read ().enabled && read ().params.get ("ev") == 1);
  apply ({ { "opacity", .75 } });
  check (!read ().enabled && read ().opacity == .75f);
  apply ({ { "enabled", true }, { "opacity", .5 } });
  check (read ().enabled && read ().opacity == .5f);
  apply ({ { "opacity", .25 },
           { "enabled", false },
           { "fields", record{ { "ev", -1. } } } });
  check (!read ().enabled && read ().opacity == .25f
         && read ().params.get ("ev") == -1);
  const auto manual = [&] (float opacity)
    {
      return actions.send (session.id (),
                           set_blend{ .target = target,
                                      .opacity = opacity,
                                      .mode = DEVELOP_BLEND_NORMAL2,
                                      .enable = activation::on_change });
    };
  check (manual (.25f) == action_result::unchanged && !read ().enabled);
  check (manual (1) == action_result::changed && read ().enabled);
  check (session.undo () && !read ().enabled);
  check (actions.send (session.id (),
                       set_blend{ target, .25f, DEVELOP_BLEND_NORMAL2 })
         == action_result::changed);
  check (read ().enabled && read ().opacity == .25f);
}
