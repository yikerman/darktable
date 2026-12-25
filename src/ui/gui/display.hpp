/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/bound_target.h"

#include <functional>
#include <gtk/gtk.h>
#include <memory>

namespace dt
{
struct display_output
{
  bound_target image;  // what a canvas shows its frames in
  bound_target device; // what everything else GTK draws reaches the monitor in
  double scale = 1;    // device pixels per logical pixel, a multiple of 1/120

  bool operator== (const display_output &) const = default;
};

// headroom the canvases are rendered for, in steps of 1/8 EV rounded down
double settled_headroom (double peak);

// follows the monitor a window is on. a compositor that converts tagged
// surfaces takes the image in linear Rec.2020 up to the headroom, and no
// monitor profile applies here. otherwise both outputs are the ICC file the
// user chose, the profile X11 publishes for the monitor, or the preference.
class window_display
{
public:
  using listener = std::function<void (const display_output &previous)>;

  // owner thread only. changed runs from the main loop or from prefer()
  window_display (GtkWindow *window, bound_target preference,
                  listener changed);
  ~window_display ();
  window_display (const window_display &) = delete;

  const display_output &output () const;
  void prefer (bound_target preference);

private:
  struct state;
  std::unique_ptr<state> data;
};
}
