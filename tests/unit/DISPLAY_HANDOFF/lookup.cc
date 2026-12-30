/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gtk_ffi.hpp"
#include "ui/platform/display.hpp"
#include "ui/platform/task.hpp"

#include <memory>
#include <semaphore>
#include <source_location>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace dt;
using namespace dt::platform;

namespace
{
void
_check (bool ok, std::source_location at = std::source_location::current ())
{
  if (!ok)
    g_error ("failed at %u", unsigned (at.line ()));
}

struct trace
{
  GMainContext *context = g_main_context_get_thread_default ();
  std::thread::id owner = std::this_thread::get_id ();
  int reads = 0, published = 0, released = 0;

  void
  check_owner () const
  {
    _check (owner == std::this_thread::get_id ());
    _check (g_main_context_is_owner (context));
  }

  struct lifetime
  {
    trace &events;
    ~lifetime ()
    {
      events.check_owner ();
      ++events.released;
    }
  };

  auto
  read (auto work)
  {
    return [this, work, keep = std::make_unique<lifetime> (*this)] (
               GCancellable *stop) -> observation
             {
               _check (owner != std::this_thread::get_id ());
               ++reads;
               work (stop);
               return managed{ 4 };
             };
  }

  auto
  publish ()
  {
    return [this] (observation value)
      {
        check_owner ();
        _check (std::get<managed> (value).headroom == 4);
        ++published;
      };
  }

  void
  finish (int attempts, int reports)
  {
    while (!released)
      g_main_context_iteration (context, true);
    _check (reads == attempts && published == reports && released == 1);
  }
};
}

int
main ()
{
  g_autoptr (GMainContext) context = g_main_context_new ();
  g_autoptr (GMainContextPusher) scope = g_main_context_pusher_new (context);
  std::vector<std::string> faults;
  gtk::fault_sink sink ([&] (const std::string &text)
                          { faults.push_back (text); });
  const auto check_faults = [&] (const std::vector<std::string> &expected)
    {
      while (g_main_context_iteration (nullptr, false))
        {
        }
      _check (faults == expected);
    };

  constexpr void (*ok) (GCancellable *) = [] (GCancellable *) {};
  constexpr void (*fail) (GCancellable *)
      = [] (GCancellable *) { throw std::runtime_error ("read"); };

  {
    trace early;
    gtk::owned<GCancellable> stop (g_cancellable_new ());
    g_cancellable_cancel (stop.get ());
    bool canceled = false;
    run_display_task (nullptr, stop.get (), early.read (ok),
                      [&] (auto *job)
                        {
                          early.check_owner ();
                          canceled = !job;
                        });
    stop.reset ();
    early.finish (0, 0);
    _check (canceled);
  }

  lookup pending;
  {
    std::binary_semaphore started (0), resume (0);
    trace stale, fresh;
    pending.start (stale.read (
                       [&] (GCancellable *stop)
                         {
                           started.release ();
                           resume.acquire ();
                           _check (g_cancellable_is_cancelled (stop));
                         }),
                   stale.publish ());
    started.acquire ();
    pending.start (fresh.read (ok), fresh.publish ());
    fresh.finish (1, 1);
    _check (!stale.released);
    resume.release ();
    stale.finish (1, 0);
  }

  // cancel after worker return but before the main context takes the reply
  for (auto work : { ok, fail })
    {
      trace late;
      {
        lookup retiring;
        retiring.start (late.read (work), late.publish ());
        while (!g_main_context_pending (context))
          std::this_thread::yield ();
        _check (!late.released);
      }
      late.finish (1, 0);
    }

  check_faults ({});

  trace failed, delivered;
  pending.start (failed.read (fail), failed.publish ());
  failed.finish (1, 0);
  pending.start (delivered.read (ok),
                 [publish = delivered.publish ()] (observation value)
                   {
                     publish (std::move (value));
                     throw std::runtime_error ("publish");
                   });
  delivered.finish (1, 1);
  check_faults ({ "read", "publish" });
}
