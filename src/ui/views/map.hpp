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
            settings_store &preferences, std::function<void ()> reveal = {},
            std::function<void (version_id)> open = {});
  ~map_view ();
  map_view (const map_view &) = delete;

  static map_view &current (desk &d);
  GtkWidget *widget () const;
  GtkWidget *canvas () const;
  GtkWidget *status () const;
  panel_instance location_panel () const;
  GtkWidget *locations_panel () const;
  GtkWidget *settings_panel () const;
  void bind_filmstrip (thumb_table &table, GtkWidget *area);
  void center (version_id id);
  void pan (int dx, int dy);
  void choose_markers ();
  void toggle_filter ();
  void reset_settings ();
  void save_settings () const;
  void selection_changed ();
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
