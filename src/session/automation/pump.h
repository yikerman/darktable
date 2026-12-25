/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <functional>
#include <glib.h>
#include <utility>

namespace dt::automation
{
// drives accepted work from a GLib main loop, only while there is any
class main_pump
{
public:
  explicit main_pump (std::function<bool ()> poll) : poll (std::move (poll)) {}
  main_pump (const main_pump &) = delete;
  ~main_pump ()
  {
    if (timer)
      g_source_remove (timer);
  }

  void
  wake ()
  {
    if (timer)
      return;
    timer = g_timeout_add (
        8,
        [] (gpointer data) -> gboolean
          {
            auto &self = *static_cast<main_pump *> (data);
            if (self.poll ())
              return G_SOURCE_CONTINUE;
            self.timer = 0;
            return G_SOURCE_REMOVE;
          },
        this);
  }

private:
  std::function<bool ()> poll;
  guint timer = 0;
};
}
