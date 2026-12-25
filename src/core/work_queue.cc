/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "core/work_queue.h"

#include <stdexcept>

namespace dt
{
// only the thread that moves a job out of accepted owns its input
void
detail::work_item::execute ()
{
  auto expected = job_status::accepted;
  if (!status.compare_exchange_strong (expected, job_status::running))
    return;
  const auto outcome = run (stop.get_token ());
  run = {};
  status.store (outcome);
  status.notify_all ();
  if (finished)
    finished ();
}

void
detail::work_item::cancel ()
{
  auto expected = job_status::accepted;
  if (status.compare_exchange_strong (expected, job_status::canceled))
    {
      run = {};
      status.notify_all ();
      if (finished)
        finished ();
    }
  else if (expected == job_status::running)
    stop.request_stop ();
}

void
detail::work_item::wait () const
{
  auto state = status.load ();
  while (state == job_status::accepted || state == job_status::running)
    {
      status.wait (state);
      state = status.load ();
    }
  if (state == job_status::canceled)
    throw job_canceled{};
}

work_queue::work_queue (std::size_t workers)
{
  if (workers == 0)
    throw std::invalid_argument ("work queue requires a worker");
  threads.reserve (workers);
  try
    {
      for (std::size_t i = 0; i < workers; ++i)
        threads.emplace_back (&work_queue::process, this);
    }
  catch (...)
    {
      drain ();
      throw;
    }
}

work_queue::~work_queue () { drain (); }

bool
work_queue::enqueue (const std::shared_ptr<detail::work_item> &item)
{
  {
    std::lock_guard lock (mutex);
    if (closed)
      return false;
    pending.push_back (item);
  }
  available.notify_one ();
  return true;
}

void
work_queue::process ()
{
  for (;;)
    {
      std::unique_lock lock (mutex);
      available.wait (lock, [this] { return closed || !pending.empty (); });
      if (pending.empty ())
        return;
      auto item = std::move (pending.front ());
      pending.pop_front ();
      lock.unlock ();
      item->execute ();
    }
}

void
work_queue::close ()
{
  {
    std::lock_guard lock (mutex);
    closed = true;
  }
  available.notify_all ();
}

void
work_queue::drain ()
{
  close ();
  for (auto &worker : threads)
    worker.join ();
  threads.clear ();
}
}
