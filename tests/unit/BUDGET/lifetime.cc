/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/lifetime.h"

using namespace dt;

int
main ()
{
  const memory_budget pool (1024);
  const pixel_rect bounds{ 7, 13, 8, 4 };
  const sample_format rgba{ color_model::rgb, channel_role::alpha };
  {
    auto view = pool.allocate (bounds, rgba).crop ({ 8, 13, 1, 1 });
    if (pool.used () != 512 || view.bounds ().width != 1)
      return 1;
    auto scratch = pool.reserve (512);
    try
      {
        auto extra = pool.reserve (SIZE_MAX);
        return 2;
      }
    catch (const std::bad_alloc &)
      {
      }
    if (pool.peak () != 1024 || pool.used () != 1024)
      return 3;
  }
  if (pool.used ())
    return 4;

  work_queue queue;
  std::promise<void> run;
  auto gate
      = queue.submit ([&] (std::stop_token) { run.get_future ().wait (); });
  auto waiting = queue.submit (
      [reservation = pool.reserve (1024)] (std::stop_token) {});
  if (pool.used () != pool.capacity ())
    return 5;
  waiting->cancel ();
  run.set_value ();
  try
    {
      waiting->get ();
      return 6;
    }
  catch (const job_canceled &)
    {
    }
  gate->get ();
  if (pool.used ())
    return 7;

  // stop before reservation, with scratch held, or with the output ready
  for (int boundary = 0; boundary <= 3; ++boundary)
    {
      std::promise<void> arrived, release;
      auto task = queue.submit (
          [&, boundary] (std::stop_token stop)
            {
              auto point = [&] (int n)
                {
                  if (n != boundary)
                    return;
                  arrived.set_value ();
                  release.get_future ().wait ();
                  check_canceled (stop);
                };
              point (0);
              auto scratch = pool.reserve (384, stop);
              point (1);
              auto image = pool.allocate (bounds, rgba, {}, stop);
              point (2);
              auto mask = pool.allocate (
                  bounds, { color_model::none, channel_role::coverage }, {},
                  stop);
              point (3);
              return image;
            });
      arrived.get_future ().wait ();
      task->cancel ();
      release.set_value ();
      try
        {
          task->get ();
          return 8;
        }
      catch (const job_canceled &)
        {
        }
      if (pool.used ())
        return 9;
    }

  for (auto capacity : { 383, 895, 1023 })
    {
      memory_budget limited (capacity);
      auto task = queue.submit (
          [=] (std::stop_token stop)
            {
              auto scratch = limited.reserve (384, stop);
              auto image = limited.allocate (bounds, rgba, {}, stop);
              auto plane = limited.allocate (
                  bounds, { color_model::none, channel_role::coverage }, {},
                  stop);
              return image;
            });
      try
        {
          task->get ();
          return 10;
        }
      catch (const std::bad_alloc &)
        {
        }
      if (limited.used () || task->status () != job_status::failed)
        return 11;
    }
  auto success
      = queue.submit ([=] (std::stop_token stop)
                        { return pool.allocate (bounds, rgba, {}, stop); });
  queue.drain ();
  {
    auto image = success->get ();
    if (pool.used () != 512
        || reinterpret_cast<std::uintptr_t> (image.raw ()->host) % 64)
      return 12;
  }
  if (pool.used ())
    return 13;
}
