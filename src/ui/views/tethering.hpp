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
class tether_view
{
public:
  tether_view (std::filesystem::path database, edit_events &events,
               browse_session &browse, work_queue &workers,
               thumb_table::loader load, bound_target monitor,
               import_options defaults = {},
               camera::provider driver = camera::gphoto ());
  ~tether_view ();
  tether_view (const tether_view &) = delete;

  GtkWidget *widget () const;
  GtkWidget *canvas () const;
  bool busy () const;
  bool connected () const;
  void refresh ();
  void set_monitor (bound_target monitor, thumb_table::loader load);

private:
  struct state;
  std::shared_ptr<state> data;
};
}
