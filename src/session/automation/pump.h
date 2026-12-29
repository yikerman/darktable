/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <atomic>
#include <functional>
#include <glib.h>
#include <memory>
#include <utility>

namespace dt::automation
{
class main_pump
{
  struct turn
  {
    std::function<bool ()> poll;
    guint timer = 0;
    bool attached = true;

    ~turn ()
    {
      if (timer)
        g_source_remove (timer);
    }

    bool
    run () const noexcept
    {
      if (!attached)
        return false;
      try
        {
          return poll ();
        }
      catch (const std::exception &e)
        {
          g_printerr ("darktable: %s\n", e.what ());
        }
      catch (...)
        {
          g_printerr ("darktable: unexpected automation error\n");
        }
      return false;
    }
  };
  std::shared_ptr<turn> owner;

public:
  explicit main_pump (std::function<bool ()> poll)
      : owner (std::make_shared<turn> (std::move (poll)))
  {
  }
  main_pump (const main_pump &) = delete;
  ~main_pump () { owner->attached = false; }

  // a completion, including a cancellation on the main thread, always
  // schedules a later turn. the worker never owns the callback or its targets
  std::function<void ()>
  remote () const
  {
    struct signal
    {
      std::weak_ptr<turn> target;
      std::atomic_flag posted{};
    };
    return [ready = std::make_shared<signal> (owner)]
      {
        if (ready->posted.test_and_set ())
          return;
        using pending = std::shared_ptr<signal>;
        g_idle_add_full (
            G_PRIORITY_DEFAULT,
            [] (gpointer data) noexcept -> gboolean
              {
                auto &s = **static_cast<pending *> (data);
                s.posted.clear ();
                if (auto target = s.target.lock ())
                  target->run ();
                return G_SOURCE_REMOVE;
              },
            new pending (ready), [] (gpointer data) noexcept
              { delete static_cast<pending *> (data); });
      };
  }

  // only the current Lua scheduler needs timed turns for suspended scripts
  void
  wake_scripts ()
  {
    if (owner->timer)
      return;
    using pending = std::weak_ptr<turn>;
    owner->timer = g_timeout_add_full (
        G_PRIORITY_DEFAULT, 8,
        [] (gpointer data) noexcept -> gboolean
          {
            if (auto target = static_cast<pending *> (data)->lock ())
              {
                if (target->run ())
                  return G_SOURCE_CONTINUE;
                target->timer = 0;
              }
            return G_SOURCE_REMOVE;
          },
        new pending (owner),
        [] (gpointer data) noexcept { delete static_cast<pending *> (data); });
  }
};
}
