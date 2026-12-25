/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace dt
{
enum class job_status
{
  accepted,
  running,
  canceled,
  failed,
  completed
};

struct job_canceled : std::exception
{
  const char *
  what () const noexcept override
  {
    return "job canceled";
  }
};

// check only at safe points. after irreversible publication return the actual
// outcome
inline void
check_canceled (std::stop_token stop)
{
  if (stop.stop_requested ())
    throw job_canceled{};
}

namespace detail
{
struct work_item
{
  std::atomic<job_status> status{ job_status::accepted };
  std::stop_source stop;
  std::function<job_status (std::stop_token)> run;
  std::function<void ()> finished;

  void execute ();
  void cancel ();
  void wait () const;
};
}

template <typename T> class job
{
  friend class work_queue;
  std::shared_ptr<detail::work_item> work;
  std::future<T> result;

  job (std::shared_ptr<detail::work_item> item, std::future<T> value)
      : work (std::move (item)), result (std::move (value))
  {
  }

public:
  job_status
  status () const
  {
    return work->status.load ();
  }
  void
  cancel () const
  {
    work->cancel ();
  }

  // consume once, independently of the queue's lifetime
  T
  get ()
  {
    work->wait ();
    return result.get ();
  }
};

// take a job once its status is final. an owner that keeps the job beside its
// input names it with part
template <typename W, typename P = std::identity>
[[nodiscard]] std::optional<W>
take_finished (std::optional<W> &work, P part = {})
{
  if (!work)
    return {};
  const auto status = std::invoke (part, *work).status ();
  if (status == job_status::accepted || status == job_status::running)
    return {};
  return std::exchange (work, {});
}

class work_queue
{
public:
  explicit work_queue (std::size_t workers = 1);
  ~work_queue ();

  // finished follows the final status, also after a cancellation. it can run
  // on any thread and must not throw, so let it only wake the owner of the job
  template <typename F>
  [[nodiscard]] auto
  submit (F task, std::function<void ()> finished = {})
      -> std::optional<job<std::invoke_result_t<F &, std::stop_token>>>
  {
    using T = std::invoke_result_t<F &, std::stop_token>;
    static_assert (!std::is_reference_v<T>);
    struct payload
    {
      F task;
      std::promise<T> result;
    };
    auto input = std::make_shared<payload> (std::move (task));
    auto item = std::make_shared<detail::work_item> ();
    auto result = input->result.get_future ();
    item->finished = std::move (finished);
    item->run = [input = std::move (input)] (std::stop_token stop)
      {
        try
          {
            if constexpr (std::is_void_v<T>)
              {
                input->task (stop);
                input->result.set_value ();
              }
            else
              input->result.set_value (input->task (stop));
            return job_status::completed;
          }
        catch (const job_canceled &)
          {
            return job_status::canceled;
          }
        catch (...)
          {
            input->result.set_exception (std::current_exception ());
            return job_status::failed;
          }
      };
    if (!enqueue (item))
      return std::nullopt;
    return job<T> (std::move (item), std::move (result));
  }

  // any thread can stop admissions. only the owner joins the workers
  void close ();
  void drain ();

private:
  bool enqueue (const std::shared_ptr<detail::work_item> &item);
  void process ();

  std::mutex mutex;
  std::condition_variable available;
  bool closed = false;
  std::deque<std::shared_ptr<detail::work_item>> pending;
  std::vector<std::thread> threads;
};
}
