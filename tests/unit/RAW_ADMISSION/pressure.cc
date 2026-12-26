/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "core/contract.hpp"
#include "runtime/lifetime.h"

#include <barrier>

using namespace dt;

static constexpr sample_format rgba{ color_model::rgb, channel_role::alpha };
static constexpr pixel_rect thumbnail{ 0, 0, 4, 4 }, view{ 0, 0, 8, 4 };
static constexpr std::size_t capacity = 1024;

static void
_permanent (const memory_budget &pool, const auto &fail)
{
  int attempts = 0;
  try
    {
      pool.evaluate (
          [&] (const memory_budget &work)
            {
              ++attempts;
              fail (work);
            });
      broken_contract ("unexpected allocation");
    }
  catch (const std::bad_alloc &)
    {
      invariant (attempts == 1);
    }
}

static void
_order (pixel_rect first, pixel_rect second, bool cancel)
{
  const memory_budget pool (capacity);
  work_queue queue;
  std::promise<void> refused;
  const auto render = [&] (std::stop_token stop)
    {
      _permanent (pool,
                  [] (const memory_budget &) { throw std::bad_alloc (); });
      _permanent (pool, [] (const memory_budget &work)
                    { return work.reserve (capacity + 1); });
      return pool.evaluate (
          [&] (const memory_budget &work)
            {
              try
                {
                  auto output = work.allocate (second, rgba);
                  auto tile = work.reserve (256);
                  return output;
                }
              catch (const std::bad_alloc &)
                {
                  refused.set_value ();
                  throw;
                }
            },
          stop);
    };
  {
    auto [held, other] = pool.evaluate (
        [&] (const memory_budget &work)
          {
            auto image = work.allocate (first, rgba);
            auto scratch = work.reserve (capacity - work.used ());
            auto task = present (queue.submit (render));
            refused.get_future ().wait ();
            if (cancel)
              {
                task.cancel ();
                try
                  {
                    task.get ();
                    broken_contract ("canceled worker returned an image");
                  }
                catch (const job_canceled &)
                  {
                  }
              }
            return std::pair{ image.crop ({ 0, 0, 1, 1 }), std::move (task) };
          });
    invariant (held.bounds ().width == 1);
    if (!cancel)
      {
        auto output = other.get ();
        invariant (output.bounds () == second && pool.used () == 768);
      }
    invariant (pool.used () == std::size_t (first.width) * 4 * 16);
    // even a crop may belong to the caller of the next render
    _permanent (pool, [] (const memory_budget &work)
                  { return work.reserve (capacity); });
  }
  invariant (!pool.used () && pool.peak () == capacity);
}

static void
_simultaneous ()
{
  const memory_budget pool (capacity);
  work_queue queue (2);
  std::barrier together (2);
  const auto render = [&] (std::stop_token stop)
    {
      int attempts = 0;
      return pool.evaluate (
          [&] (const memory_budget &work)
            {
              auto scratch = work.reserve (512);
              if (++attempts == 1)
                together.arrive_and_wait ();
              try
                {
                  return work.allocate (thumbnail, rgba);
                }
              catch (const std::bad_alloc &)
                {
                  // neither worker releases scratch before both refusals
                  together.arrive_and_wait ();
                  throw;
                }
            },
          stop);
    };
  {
    auto a = queue.submit (render);
    auto b = queue.submit (render);
    auto x = a->get ();
    auto y = b->get ();
    invariant (x.bounds () == thumbnail && y.bounds () == thumbnail
               && pool.used () == 512);
  }
  invariant (!pool.used () && pool.peak () == capacity);
}

int
main ()
{
  _order (thumbnail, view, false);
  _order (view, thumbnail, false);
  _order (thumbnail, view, true);
  _simultaneous ();
}
