/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <array>
#include <functional>
#include <gtk/gtk.h>

namespace dt
{
enum class panel_side
{
  left,
  right,
  bottom,
  header,
  top_toolbar,
  bottom_toolbar
};
enum class panel_slot
{
  start,
  middle,
  end
};

inline constexpr std::array panel_sides{
  panel_side::left,   panel_side::right,       panel_side::bottom,
  panel_side::header, panel_side::top_toolbar, panel_side::bottom_toolbar
};

struct panel_region
{
  GtkWidget *widget;
  std::array<GtkBox *, 3> slots;
  GtkWidget *border = nullptr, *handle = nullptr;
};

// borrowed from the window until its workspace is replaced
struct workspace
{
  GtkBox *toolbar, *left, *right, *bottom;
  GtkWidget *center;
  std::array<panel_region, panel_sides.size ()> regions;

  const panel_region &
  region (panel_side side) const
  {
    return regions[unsigned (side)];
  }
  GtkBox *
  slot (panel_side side, panel_slot place = panel_slot::middle) const
  {
    return region (side).slots[unsigned (place)];
  }
  void show (panel_side side, bool visible) const;
  void
  show_sidebar (GtkBox *box, bool visible) const
  {
    show (box == left ? panel_side::left : panel_side::right, visible);
  }
  // a view with no saved width inherits the last drag on this side
  void set_size (panel_side side, int pixels, int initial = 0) const;
  int size (panel_side side) const;
  void controls (bool visible) const;
  void bind (panel_side side, std::function<void ()> toggle,
             std::function<void ()> hide,
             std::function<void ()> constrained) const;
};

GtkWindow *open_window (GtkApplication *app, const char *title);
workspace show_workspace (GtkWindow *window, GtkWidget *center,
                          bool desktop = false);
void move_panel (GtkWidget *panel, GtkBox *destination);
void next_frame (GtkWidget *receiver, std::function<void ()> run);
}
