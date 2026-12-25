/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "session/automation/commands.h"

typedef struct _GDBusConnection GDBusConnection;

namespace dt
{
struct dbus_host
{
  std::string data_dir, config_dir;
  std::function<void ()> quit{};
  std::function<void (version_id)>
      open{}; // shows an image that Open has imported
  // absent without an interpreter. the receiver hears exactly one result.
  std::function<void (const std::string &code,
                      std::function<void (bool, const std::string &)>)>
      lua{};
};

// org.darktable.service on the connection the caller chose. replies arrive
// while the caller's main loop polls the command service, and stay valid if
// this object has gone by then.
class dbus_service
{
public:
  dbus_service (GDBusConnection *connection,
                automation::command_service &commands, dbus_host host);
  ~dbus_service ();
  dbus_service (const dbus_service &) = delete;
  bool connected () const;

private:
  struct state;
  std::shared_ptr<state> data;
};
}
