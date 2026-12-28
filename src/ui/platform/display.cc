/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/platform/display.hpp"
#include "ui/gtk_ffi.hpp"

#include <exception>
#include <stdexcept>
#include <utility>

namespace dt::platform
{
void
lookup::cancel::operator() (GCancellable *ticket) const noexcept
{
  g_cancellable_cancel (ticket);
  g_object_unref (ticket);
}

void
lookup::start (std::move_only_function<observation (GCancellable *)> read,
               report publish)
{
  struct query
  {
    std::move_only_function<observation (GCancellable *)> read;
    observation result{};
    std::exception_ptr error{};
  };

  auto request = std::make_unique<query> (std::move (read));
  auto *state = request.get ();
  ticket.reset (g_cancellable_new ());
  gtk::async (
      [publish = std::move (publish),
       request = std::move (request)] (GObject *, GAsyncResult *reply)
        {
          auto *task = G_TASK (reply);
          if (!g_task_propagate_boolean (task, nullptr))
            return;
          if (request->error)
            std::rethrow_exception (request->error);
          publish (std::move (request->result));
        },
      [&] (GAsyncReadyCallback callback, gpointer data)
        {
          gtk::owned<GTask> task (
              g_task_new (nullptr, ticket.get (), callback, data));
          g_task_set_task_data (task.get (), state, nullptr);
          g_task_run_in_thread (
              task.get (),
              [] (GTask *task, gpointer, gpointer state_data,
                  GCancellable *stop) noexcept
                {
                  if (g_task_return_error_if_cancelled (task))
                    return;
                  auto &request = *static_cast<query *> (state_data);
                  try
                    {
                      request.result = request.read (stop);
                    }
                  catch (...)
                    {
                      request.error = std::current_exception ();
                    }
                  g_task_return_boolean (task, true);
                });
        });
}

monitor_icc
monitor_profile (pinned_asset bytes)
{
  try
    {
      auto target = bind_target ({ DT_COLORSPACE_FILE, "",
                                   DT_INTENT_RELATIVE_COLORIMETRIC, 0,
                                   DT_HDR_REFERENCE_WHITE_NITS },
                                 std::move (bytes));
      if (target.model == color_model::rgb)
        return target;
    }
  catch (const std::invalid_argument &)
    {
    } // a broken profile describes no monitor
  return {};
}

#if !defined(__APPLE__) && !defined(_WIN32)
observer observe_x11 (GdkSurface *, report);
observer observe_wayland (GdkSurface *, report);

observer
observe ([[maybe_unused]] GdkSurface *surface, [[maybe_unused]] report publish)
{
#ifdef DT_WAYLAND
  if (auto feedback = observe_wayland (surface, publish))
    return feedback;
#endif
#ifdef DT_X11
  return observe_x11 (surface, std::move (publish));
#else
  return {};
#endif
}
#endif
}
