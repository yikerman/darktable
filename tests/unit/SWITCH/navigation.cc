/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/exposure/settings.h"
#include "session/edit_switch.h"
#include "tests/unit/support/profile.h"

#include <fstream>

using namespace dt;

int
main ()
{
  cases::profile paths;
  catalog_store store (paths.database);
  edit_events events;
  std::ofstream (paths.output / "a") << 'A';
  std::ofstream (paths.output / "b") << 'B';
  const auto a = import_source (store, events, paths.output / "a");
  const auto b = import_source (store, events, paths.output / "b");
  edit_switch active (events);
  if (!active.open (store, a))
    return 1;
  const auto first = active.current ();
  const auto id = first->document.editor.id ();
  const instance_id op{ 1 };
  first->actions.send (id, add_instance{ { op, exposure_settings{ 1 } } });
  const auto drag = first->actions.begin (id, op, exposure_field::ev);
  first->actions.send (id, set_exposure{ op, exposure_field::ev, 2, drag });
  const auto slow = active.request (store, b).value ();
  if (first->document.editor.dragging () || first->document.dirty ()
      || active.current () != first)
    return 2;

  auto loaded = std::make_shared<bound_image> (store, b, events);
  const auto back = active.request (store, a).value ();
  auto reopened = std::make_shared<bound_image> (store, a, events);
  if (!active.complete (back, reopened) || active.complete (slow, loaded)
      || active.current () != reopened)
    return 3;
  if (reopened->actions.send (id,
                              set_exposure{ op, exposure_field::ev, 5, drag })
          != action_result::rejected
      || first->actions.send (id, end_drag{ *drag })
             != action_result::rejected)
    return 4;
  const auto now = reopened->document.editor.id ();
  if (now == id
      || reopened->document.editor.current ()
                 ->stack[0]
                 .params.as<exposure_settings> ()
                 .ev
             != 1)
    return 5;
  const auto next = active.request (store, b).value ();
  reopened->actions.send (now, set_exposure{ op, exposure_field::ev, 3 });
  if (active.complete (next, loaded) || !reopened->document.dirty ())
    return 6;
  first->actions.send (id, set_exposure{ op, exposure_field::ev, 4 });
  if (!first->document.save (store, events))
    return 7;
  if (active.request (store, b) || active.requested ()
      || active.current () != reopened || !reopened->document.dirty ())
    return 8;
}
