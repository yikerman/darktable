/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "session/catalog_history.hpp"
#include "session/map_settings.hpp"
#include "ui/dtgtk/thumbtable.hpp"
#include "ui/libs/utility.hpp"

namespace dt
{
class geotagging;
class map_view
{
public:
  map_view (catalog_store &store, edit_events &events, browse_session &browse,
            work_queue &workers, thumb_table::loader load,
            catalog_history &history, geotagging &tagging,
            std::function<void ()> reveal = {});
  ~map_view ();
  map_view (const map_view &) = delete;

  GtkWidget *widget () const;
  GtkWidget *canvas () const;
  panel_instance location_panel () const;
  geo::viewport viewport () const;
  void refresh ();
  void set_loader (thumb_table::loader load);
  bool busy () const;
  void local_tiles (std::filesystem::path directory);
  void load_track (std::filesystem::path path);

private:
  struct state;
  std::shared_ptr<state> data;
};
}
