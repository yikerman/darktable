/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "runtime/frame_output.h"
#include "session/camera_session.hpp"

namespace dt::camera
{
struct report
{
  std::optional<std::vector<address>> devices{};
  std::optional<capabilities> opened{};
  std::shared_ptr<const destination> target{};
  std::optional<std::vector<property>> properties{};
  std::optional<std::vector<object>> files{};
  std::optional<render_frame> image{};
  std::optional<bool> streaming{};
  std::vector<arrival> arrivals{};
  std::vector<version_id> imported{}; // committed even after disconnect
  std::string error{};
  // poll again after this, unless told to earlier
  std::optional<std::chrono::milliseconds> wait{};
  bool lost = false, canceled = false, completed = false;
};

// poll on the owner thread. at most one operation holds the camera and
// each new connection replaces the entire previous set of pending replies.
// news calls on any thread when a poll has something to return
class controller
{
public:
  controller (std::filesystem::path database, work_queue &workers,
              bound_target monitor, provider driver = gphoto (),
              std::function<void ()> news = {});
  ~controller ();
  controller (const controller &) = delete;

  bool available () const;
  bool connected () const;
  bool busy () const;
  void detect ();
  void connect (address id, destination settings);
  void disconnect ();
  void cancel ();
  // drain the old visit even if another starts before the next poll
  void leave ();
  void start (destination settings);
  void restart_sequence ();
  void change (std::string key, value setting);
  void read_settings ();
  void capture (sequence settings);
  void list ();
  void download (std::vector<object> files);
  void thumbnail (object file);
  void live (bool on);
  void frame_rate (int fps);
  void set_monitor (bound_target monitor);
  // a hidden consumer drains transfers but starts no background reads
  report poll (bool monitor = true);

private:
  struct state;
  std::unique_ptr<state> impl;
};
}
