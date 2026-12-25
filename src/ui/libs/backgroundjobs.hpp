/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/work_queue.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/messages.hpp"

namespace dt
{
// what a job tells the user at its end
struct job_report
{
  std::string summary;
  severity level = severity::note;
  std::vector<std::string> details{};
};

// written by the worker, read by the display
struct job_progress
{
  std::atomic<double> fraction{ -1 }; // negative while unknown
  void
  operator() (std::size_t done, std::size_t total)
  {
    fraction = total ? double (done) / total : -1;
  }
};

struct job_entry
{
  std::uint64_t id;
  std::string label;
  double fraction; // negative while unknown
  bool canceling;
};

// background work the user sees. every job has its own progress, cancellation
// and result. finish runs on the owner's thread, not at all once the board is
// gone
class job_board
{
public:
  job_board (work_queue &workers, message_log &log)
      : workers (workers), log (log)
  {
  }
  ~job_board ();
  job_board (const job_board &) = delete;

  // T work(std::stop_token, job_progress &) on a worker
  // job_report finish(std::optional<T>, bool canceled). without a result it
  // was canceled before one existed. a failure of the work is reported by the
  // board
  template <typename Work, typename Finish>
  std::uint64_t
  start (std::string label, Work work, Finish finish)
  {
    using T = std::invoke_result_t<Work &, std::stop_token, job_progress &>;
    auto progress = std::make_shared<job_progress> ();
    auto task = workers.submit (
        [work = std::move (work), progress] (std::stop_token stop) mutable
          { return work (stop, *progress); }, done.remote ());
    if (!task)
      throw std::runtime_error ("job queue closed");
    auto shared = std::make_shared<job<T>> (std::move (*task));
    return add ({ 0, std::move (label), progress,
                  [shared] { return shared->status (); },
                  [shared] { shared->cancel (); },
                  [shared, finish = std::move (finish)] (bool canceled) mutable
                    {
                      std::optional<T> result;
                      try
                        {
                          result.emplace (shared->get ());
                        }
                      catch (const job_canceled &)
                        {
                          canceled = true;
                        }
                      return finish (std::move (result), canceled);
                    } });
  }

  void cancel (std::uint64_t id);
  bool
  busy () const
  {
    return !running.empty ();
  }
  std::vector<job_entry> entries () const;
  // for the one display, when a job starts, ends or is being canceled. the
  // progress is in entries()
  std::function<void ()> changed{};

private:
  struct item
  {
    std::uint64_t id;
    std::string label;
    std::shared_ptr<job_progress> progress;
    std::function<job_status ()> status;
    std::function<void ()> stop;
    std::function<job_report (bool)> finish;
    bool canceled = false;
  };
  std::uint64_t add (item job);
  void poll ();

  work_queue &workers;
  message_log &log;
  std::vector<item> running;
  std::uint64_t serial = 0;
  gtk::wakeup done{ [this] { poll (); } };
};

// one row per job with its progress and a cancel button
GtkWidget *job_list (job_board &board);
}
