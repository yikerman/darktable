/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gtk_ffi.hpp"
#include "ui/platform/display.hpp"

#include <AppKit/AppKit.h>
#include <gdk/macos/gdkmacos.h>
#include <utility>

namespace dt::platform
{
namespace
{
struct screen
{
  NSWindow *window;
  report publish;
  id moved, brightness;

  screen (GdkSurface *surface, report notify)
      : window (
            static_cast<NSWindow *> (gdk_macos_surface_get_native (surface))),
        publish (std::move (notify))
  {
    auto *center = NSNotificationCenter.defaultCenter;
    auto update = ^(NSNotification *) {
      gtk::entry<+[] (screen *owner) { owner->refresh (); }> (this);
    };
    moved = [center addObserverForName:NSWindowDidChangeScreenNotification
                                object:window
                                 queue:nil
                            usingBlock:update];
    brightness = [center
        addObserverForName:NSApplicationDidChangeScreenParametersNotification
                    object:nil
                     queue:nil
                usingBlock:update];
  }

  ~screen ()
  {
    [NSNotificationCenter.defaultCenter removeObserver:moved];
    [NSNotificationCenter.defaultCenter removeObserver:brightness];
  }

  void
  refresh () const
  {
    NSScreen *monitor = window.screen;
    // a reference preset fixes headroom independently of brightness
    const double reference
        = monitor.maximumReferenceExtendedDynamicRangeColorComponentValue;
    const double current
        = monitor.maximumExtendedDynamicRangeColorComponentValue;
    publish (managed{ reference > 0 ? reference : current });
  }
};
}

observer
observe (GdkSurface *surface, report publish)
{
  return [owner = std::make_unique<screen> (surface, std::move (publish))] (
             display_profile_source) { owner->refresh (); };
}
}
