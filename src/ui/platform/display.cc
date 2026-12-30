/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/platform/display.hpp"
#include "ui/platform/task.hpp"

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
  ticket.reset (g_cancellable_new ());
  run_display_task (nullptr, ticket.get (), std::move (read),
                    [publish = std::move (publish)] (auto *job)
                      {
                        if (job)
                          publish (job->take ());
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
