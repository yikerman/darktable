/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "session/camera.hpp"
#include "ui/dtgtk/thumbtable.hpp"
#include "ui/gui/messages.hpp"

namespace dt
{
class settings_store;

// one mount belongs to the open catalog. import and tethering subscribe
// only while visible and never retain a callback into the other view
class camera_mount
{
public:
  camera_mount (std::filesystem::path database, edit_events &events,
                work_queue &workers, bound_target monitor,
                camera::provider driver,
                std::function<void (std::string, severity)> report = {},
                std::function<void (const std::string &)> remember = {},
                camera::delivery_queue queue = {});
  bool available () const;
  bool ready () const;
  bool needs_destination () const;
  void import_panel (GtkBox *parent, settings_store &settings,
                     std::function<import_options ()> options,
                     std::function<void ()> enter);

private:
  friend class tether_view;
  struct state;
  std::shared_ptr<state> data;
};

class tether_view
{
  struct state;

public:
  struct host
  {
    std::function<void (const camera::arrival &)> open_roll;
    std::function<void ()> lost;
    std::function<thumb_table::loader ()> still;
    std::function<void (std::shared_ptr<const render_frame>)> scope;
    settings_store *settings = nullptr;
  };

  struct command
  {
    const char *name, *label, *icon;
    void (*invoke) (state &);
    guint key = 0;
    bool toggle = false;
  };
  static std::span<const command, 10> controls ();
  void activate (std::size_t index);
  void capture ();

  tether_view (std::filesystem::path database, edit_events &events,
               browse_session &browse, work_queue &workers,
               thumb_table::loader load, bound_target monitor,
               import_options defaults = {},
               camera::provider driver = camera::gphoto ());
  tether_view (std::filesystem::path database, browse_session &browse,
               work_queue &workers, thumb_table::loader load,
               bound_target monitor, import_options defaults,
               const camera_mount &mounted, host callbacks);
  ~tether_view ();
  tether_view (const tether_view &) = delete;

  GtkWidget *widget () const;
  GtkWidget *canvas () const;
  GtkWidget *tools () const;
  GtkWidget *session_panel () const;
  GtkWidget *live_panel () const;
  bool busy () const;
  bool connected () const;
  void watch (thumb_table &table);
  void refresh ();
  void set_monitor (bound_target monitor, thumb_table::loader load);

private:
  std::shared_ptr<state> data;
};
}
