/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "core/work_queue.h"

#include <array>
#include <barrier>
#include <cstdlib>
#include <latch>
#include <stdexcept>

using namespace dt;

static void
_require (bool condition)
{
  if (!condition)
    std::abort ();
}

static void
_cancellation ()
{
  work_queue queue;
  std::latch running{ 1 }, stopped{ 1 };
  auto active = queue.submit (
      [&] (std::stop_token stop)
        {
          std::stop_callback wake (stop, [&] { stopped.count_down (); });
          running.count_down ();
          stopped.wait ();
          check_canceled (stop);
        });
  running.wait ();
  _require (active->status () == job_status::running);

  auto input = std::make_shared<int> (2);
  std::weak_ptr<const int> held = input;
  auto waiting = queue.submit ([input = std::move (input)] (std::stop_token)
                                 { std::abort (); });
  _require (waiting->status () == job_status::accepted && !held.expired ());
  waiting->cancel ();
  _require (held.expired ());
  for (auto &task : { &*waiting, &*active })
    {
      task->cancel ();
      try
        {
          task->get ();
          std::abort ();
        }
      catch (const job_canceled &)
        {
        }
      _require (task->status () == job_status::canceled);
    }
}

static void
_close_during_delivery ()
{
  std::optional<job<std::unique_ptr<int>>> delivery;
  std::optional<job<void>> failed;
  std::atomic<int> count{ 0 };
  {
    work_queue queue;
    std::latch published{ 1 }, finish{ 1 };
    delivery = queue.submit (
        [&, input = std::make_unique<int> (42)] (std::stop_token stop) mutable
          {
            check_canceled (stop);
            published.count_down ();
            finish.wait ();
            return std::move (input);
          });
    published.wait ();
    failed = queue.submit ([] (std::stop_token)
                             { throw std::range_error ("invalid input"); });
    (void)queue.submit ([&] (std::stop_token) { ++count; });
    queue.close ();
    _require (!queue.submit ([] (std::stop_token) { std::abort (); }));
    delivery->cancel ();
    finish.count_down ();
    queue.drain ();
  }
  _require (count == 1 && delivery->status () == job_status::completed);
  _require (*delivery->get () == 42);
  try
    {
      failed->get ();
      std::abort ();
    }
  catch (const std::range_error &)
    {
    }
  _require (failed->status () == job_status::failed);
}

static void
_contended_shutdown ()
{
  constexpr int producers = 4, per_thread = 256;
  std::array<std::atomic<int>, producers * per_thread> starts{};
  std::array<std::optional<job<int>>, producers * per_thread> jobs;
  std::barrier race (producers + 1);
  {
    work_queue queue (4);
    std::vector<std::jthread> writers;
    for (int p = 0; p < producers; ++p)
      writers.emplace_back (
          [&, p]
            {
              for (int n = 0; n < per_thread; ++n)
                {
                  if (n == per_thread / 2)
                    race.arrive_and_wait ();
                  const int i = p * per_thread + n;
                  jobs[i] = queue.submit (
                      [&, i] (std::stop_token stop)
                        {
                          ++starts[i];
                          check_canceled (stop);
                          return i;
                        });
                  if (n < per_thread / 2)
                    _require (jobs[i].has_value ());
                  if (jobs[i] && i % 2)
                    jobs[i]->cancel ();
                }
            });
    race.arrive_and_wait ();
    queue.close ();
  }
  for (int i = 0; i < producers * per_thread; ++i)
    {
      if (!jobs[i])
        {
          _require (starts[i] == 0);
          continue;
        }
      auto &task = *jobs[i];
      task.cancel ();
      try
        {
          _require (task.get () == i && starts[i] == 1
                    && task.status () == job_status::completed);
        }
      catch (const job_canceled &)
        {
          _require (i % 2 && starts[i] <= 1
                    && task.status () == job_status::canceled);
        }
    }
}

int
main ()
{
  _cancellation ();
  _close_during_delivery ();
  _contended_shutdown ();
}
