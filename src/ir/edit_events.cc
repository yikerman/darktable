/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_events.h"

#include <utility>

namespace dt
{
edit_events::subscription
edit_events::subscribe (listener receive)
{
  std::erase_if (listeners, [] (const auto &slot) { return slot.expired (); });
  auto slot = std::make_shared<const listener> (std::move (receive));
  listeners.push_back (slot);
  return slot;
}

void
edit_events::wake_after_publication (std::function<void ()> wake)
{
  if (publishing ())
    wakes.push_back (std::move (wake));
  else
    wake ();
}

void
edit_events::publish (edit_event event)
{
  pending.push_back (std::move (event));
  if (pending.size () > 1)
    return;

  const auto notify = [&]
    {
      for (auto &wake : std::exchange (wakes, {}))
        wake ();
    };
  try
    {
      while (!pending.empty ())
        {
          // callbacks may detach another receiver, subscribe or enqueue a
          // later change
          const auto receivers = listeners;
          for (const auto &slot : receivers)
            if (auto receive = slot.lock ())
              (*receive) (pending.front ());
          pending.pop_front ();
        }
    }
  catch (...)
    {
      pending.clear ();
      notify ();
      throw;
    }
  notify ();
}
}
