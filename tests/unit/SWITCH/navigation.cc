/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/exposure/settings.h"
#include "session/edit_switch.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/profile.h"

#include <semaphore>

using namespace dt;

int
main ()
{
  cases::profile paths;
  catalog_store store (paths.database);
  edit_events events;
  const auto one = paths.output / "a.tif", two = paths.output / "b.tif";
  cases::write_chart (one);
  cases::write_chart (two, 3);
  const auto a = import_source (store, events, one);
  const auto b = import_source (store, events, two);
  std::counting_semaphore<> wake (0);
  work_queue queue;
  edit_switch active (store, events, queue, [&] { wake.release (); });
  const auto settle = [&]
    {
      while (active.requested () || active.saving ())
        {
          if (!wake.try_acquire_for (std::chrono::seconds (5)))
            throw std::runtime_error ("missing completion");
          active.poll_save ();
          active.poll_open ();
        }
    };
  active.request (a);
  settle ();
  const auto first = active.current ();
  const auto id = first->document.editor.id ();
  const instance_id op{ 1 };
  first->actions.send (id, add_instance{ { op, exposure_settings{ 1 } } });
  const auto drag = first->actions.begin (id, op, exposure_field::ev);
  first->actions.send (id, set_exposure{ op, exposure_field::ev, 2, drag });
  active.request (b);
  if (first->document.editor.dragging () || !active.saving ()
      || active.current () != first)
    return 2;

  // before acknowledgment, even if the first write is already on disk
  first->actions.send (id, set_exposure{ op, exposure_field::ev, 3 });
  active.request (a);
  if (active.requested () || active.current () != first || active.durable ())
    return 3;
  settle ();
  active.request (b);
  settle ();
  if (active.current ()->document.version ().id != b
      || active.current ()->actions.send (
             id, set_exposure{ op, exposure_field::ev, 5, drag })
             != action_result::rejected
      || first->actions.send (id, end_drag{ *drag })
             != action_result::rejected)
    return 4;
  active.request (a);
  settle ();
  const auto reopened = active.current ();
  const auto now = reopened->document.editor.id ();
  if (now == id
      || reopened->document.editor.current ()
                 ->stack[0]
                 .params.as<exposure_settings> ()
                 .ev
             != 3)
    return 5;

  // undo to the old durable root before the new save is acknowledged
  reopened->actions.send (now, set_exposure{ op, exposure_field::ev, 4 });
  active.save ();
  reopened->actions.send (now, undo{});
  if (active.durable ())
    return 6;
  active.request (b);
  settle ();
  if (*document_session::open (store, a).editor.current ()
      != *reopened->document.editor.accepted ())
    return 7;
  std::binary_semaphore release (0);
  auto gate = queue.submit ([&] (std::stop_token) { release.acquire (); });
  active.request (a);
  active.poll_open ();
  active.request (b);
  release.release ();
  gate->get ();
  settle ();
  if (active.current ()->document.version ().id != b)
    return 8;
}
