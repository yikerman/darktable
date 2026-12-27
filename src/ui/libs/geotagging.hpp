/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/work_queue.h"
#include "session/catalog_history.hpp"
#include "session/geotagging.hpp"
#include "ui/gui/settings.hpp"

namespace dt
{
class browse_session;
class geotagging
{
public:
  geotagging (catalog_store &store, edit_events &events,
              browse_session &browse, work_queue &workers,
              catalog_history &history, settings_store &settings);

  GtkWidget *widget ();
  void refresh ();
  void reset ();
  void map (std::function<void (bool fit)> redraw);
  void load_track (const std::filesystem::path &path);
  bool busy () const;
  std::span<const geo::segment> segments () const;
  const geo::edits &preview () const;
  void hide_preview ();

private:
  struct state;
  std::shared_ptr<state> data;
};
}
