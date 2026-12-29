/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "session/automation/dbus.hpp"
#include "ui/gtk_ffi.hpp"
#ifdef DT_LUA
#include "ui/libs/utility.hpp"
#include "ui/lua/desktop.hpp"
#endif

namespace dt
{
class darkroom;
class desk;

std::optional<automation::live_document>
script_document (darkroom *room, version_id id, std::function<void ()> wake);

class desktop_automation
{
public:
  desktop_automation (desk &host, GDBusConnection &bus);
  void set_engine ();
  void show_view ();
  void update ();
  void stop ();
  void drain (std::function<void ()> done);
  bool
  draining () const
  {
    return bool (settled);
  }

private:
  void poll ();
  void open (version_id id);

  desk &owner;
  gtk::wakeup pump{ [this] { poll (); } };
  automation::command_service commands;
#ifdef DT_LUA
  void mount (const automation::lua_panel &panel);
  std::set<version_id> selected;
  std::optional<session_id> loaded;
  std::vector<panel_host::handle> panels;
  automation::lua_runtime lua;
  std::optional<automation::lua_desktop> view;
#endif
  std::optional<dbus_service> remote;
  std::function<void ()> settled;
};
}
