/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "session/camera.hpp"
#include "ui/dtgtk/thumbtable.hpp"

namespace dt
{
// one mount belongs to the open catalog. import and tethering subscribe
// only while visible and never retain a callback into the other view
class camera_mount
{
public:
  camera_mount (std::filesystem::path database, edit_events &events,
                work_queue &workers, bound_target monitor,
                camera::provider driver,
                std::function<void (std::string)> report = {},
                std::function<void (const std::string &)> remember = {});
  bool available () const;
  bool ready () const;
  void import_panel (GtkBox *parent, std::function<import_options ()> options,
                     std::function<void ()> enter);

private:
  friend class tether_view;
  struct state;
  std::shared_ptr<state> data;
};

class tether_view
{
public:
  tether_view (std::filesystem::path database, edit_events &events,
               browse_session &browse, work_queue &workers,
               thumb_table::loader load, bound_target monitor,
               import_options defaults = {},
               camera::provider driver = camera::gphoto ());
  tether_view (std::filesystem::path database, browse_session &browse,
               work_queue &workers, thumb_table::loader load,
               bound_target monitor, import_options defaults,
               const camera_mount &mounted,
               std::function<void (const camera::arrival &)> open_roll = {});
  ~tether_view ();
  tether_view (const tether_view &) = delete;

  GtkWidget *widget () const;
  GtkWidget *canvas () const;
  GtkWidget *tools () const;
  bool busy () const;
  bool connected () const;
  void refresh ();
  void set_monitor (bound_target monitor, thumb_table::loader load);

private:
  struct state;
  std::shared_ptr<state> data;
};
}
