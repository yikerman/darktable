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
  std::optional<std::vector<card_file>> files{};
  std::optional<object> file_added{};
  std::optional<render_frame> image{};
  std::optional<bool> streaming{};
  std::vector<arrival> arrivals{};
  std::vector<version_id> imported{}; // committed even after disconnect
  std::string error{};
  // poll again after this, unless told to earlier
  std::optional<std::chrono::milliseconds> wait{};
  bool lost = false, canceled = false, completed = false;
};

// the desktop orders imports with catalog backups. completion and cancellation
// run on the owner thread, including cancellation before dispatch
enum class delivery_kind
{
  card,
  tether,
  shutter
};
using delivery_work = std::move_only_function<report (std::stop_token)>;
struct delivery_queue
{
  std::function<std::string ()> shutter_refusal;
  std::function<std::function<void ()> (delivery_kind, delivery_work,
                                        std::function<void (report)>)>
      submit;
};

// poll on the owner thread. at most one operation holds the camera and
// each new connection replaces the entire previous set of pending replies.
// news calls on any thread when a poll has something to return
class controller
{
public:
  controller (std::filesystem::path database, work_queue &workers,
              bound_target monitor, provider driver = gphoto (),
              std::function<void ()> news = {}, delivery_queue queue = {});
  ~controller ();
  controller (const controller &) = delete;

  bool available () const;
  bool connected () const;
  bool busy () const;
  void detect ();
  void connect (address id, destination settings);
  void mount (address id, std::function<destination ()> capture);
  void disconnect ();
  void cancel ();
  // drain the old visit even if another starts before the next poll
  void leave ();
  void start (destination settings);
  void restart_sequence ();
  void change (std::string key, value setting);
  void read_settings ();
  void capture (sequence settings);
  void list (bool hints = false);
  void download (std::vector<card_file> files);
  void import_card (std::vector<card_file> files, import_options settings);
  void thumbnail (object file);
  void live (bool on);
  void frame_rate (int fps);
  void set_monitor (bound_target monitor);
  // a hidden consumer drains transfers but starts no background reads
  report poll (bool monitor = true);

private:
  void open (address id, std::function<destination ()> capture,
             bool require_capture);
  struct state;
  std::unique_ptr<state> impl;
};
}
