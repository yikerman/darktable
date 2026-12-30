/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ui/gtk_ffi.hpp"

#include <exception>
#include <memory>
#include <utility>

#ifdef __SANITIZE_THREAD__
#include <sanitizer/tsan_interface.h>
#endif

namespace dt::platform
{
// with return-on-cancel off, GTask delivers the reply only after the worker
// returns. the worker can borrow the job owned by the reply
void
run_display_task (GApplication *app, GCancellable *ticket, auto work,
                  auto finish)
{
  using result = decltype (work (ticket));
  struct job
  {
    decltype (work) run;
    result value{};
    std::exception_ptr error{};

    static void
    execute (GTask *task, gpointer, gpointer state,
             GCancellable *stop) noexcept
    {
#ifdef __SANITIZE_THREAD__
      __tsan_acquire (state);
#endif
      if (!g_task_return_error_if_cancelled (task))
        {
          auto &request = *static_cast<job *> (state);
          try
            {
              request.value = request.run (stop);
            }
          catch (...)
            {
              request.error = std::current_exception ();
            }
          g_task_return_boolean (task, true);
        }
#ifdef __SANITIZE_THREAD__
      __tsan_release (state);
#endif
    }

    result
    take ()
    {
      if (error)
        std::rethrow_exception (error);
      return std::move (value);
    }
  };

  auto owner = std::make_unique<job> (std::move (work));
  auto *payload = owner.get ();
  gtk::async (
      [finish = std::move (finish),
       owner = std::move (owner)] (GObject *, GAsyncResult *reply)
        {
#ifdef __SANITIZE_THREAD__
          __tsan_acquire (owner.get ());
#endif
          finish (g_task_propagate_boolean (G_TASK (reply), nullptr)
                      ? owner.get ()
                      : nullptr);
        },
      [=] (GAsyncReadyCallback callback, gpointer data) noexcept
        {
          gtk::owned<GTask> task (g_task_new (app, ticket, callback, data));
          g_task_set_task_data (task.get (), payload, nullptr);
#ifdef __SANITIZE_THREAD__
          __tsan_release (payload);
#endif
          g_task_run_in_thread (task.get (), job::execute);
        });
}
}
