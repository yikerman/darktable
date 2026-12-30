/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/source.h"
#include "core/work_queue.h"

#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>

namespace dt::camera
{
struct address
{
  std::string model, port;
  bool operator== (const address &) const = default;
};

struct object
{
  std::string folder, name;
  auto operator<=> (const object &) const = default;
};

struct card_file
{
  object remote;
  std::optional<std::int64_t> modified{}; // camera time in Unix seconds
  bool known = false;

  std::string
  path () const
  {
    return (remote.folder == "/" ? remote.folder : remote.folder + "/")
           + remote.name;
  }
  bool raw () const;
};

using value = std::variant<std::string, bool, float, int>;

struct property
{
  std::string key, label;
  value current;
  bool writable = true;
  std::vector<std::string> choices{};
  float minimum = 0, maximum = 0, step = 0;
};

struct capabilities
{
  bool capture, preview;
};

struct settings_changed
{
};
using event = std::variant<std::monostate, object, settings_changed>;
struct disconnected : std::runtime_error
{
  using std::runtime_error::runtime_error;
};

// the connected device has one serialized owner. replies own their data
// independently of the driver's lifetime, including after an unplug
struct device
{
  virtual ~device () = default;
  virtual capabilities supports () const = 0;
  virtual std::vector<property> settings (std::stop_token stop) = 0;
  virtual void set (const std::string &key, const value &next,
                    std::stop_token stop) = 0;
  virtual object capture (std::stop_token stop) = 0;
  virtual void keep_alive (std::stop_token stop) = 0;
  virtual event listen (std::stop_token stop) = 0;
  virtual std::vector<card_file> files (std::stop_token stop) = 0;
  virtual pinned_source download (const object &file, bool thumbnail,
                                  std::stop_token stop) = 0;
  virtual pinned_source preview (std::stop_token stop) = 0;
};

struct provider
{
  std::function<std::vector<address> (std::stop_token)> detect;
  std::function<std::unique_ptr<device> (const address &, std::stop_token)>
      connect;
};

provider gphoto ();
}
