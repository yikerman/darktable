/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "session/lua/runtime.h"

#include <gtk/gtk.h>

namespace dt::automation
{
struct lua_place
{
  std::string view, container;
  int position;
};

// widget is borrowed. the host parents it, and may drop it at any time.
struct lua_panel
{
  std::string id, label;
  bool expandable;
  std::vector<lua_place> places;
  GtkWidget *widget;
  std::function<void ()> reset{}; // absent if the script does not offer one
};

struct lua_desktop_host
{
  browse_session *browse = nullptr;
  std::string view = "lighttable";
  std::function<void ()> selection_changed{}; // after a script selected images
  std::function<void (const lua_panel &)>
      mount{}; // absent while there is nowhere to show a panel
};

// GTK4 widgets and view state for scripts. destroying it closes the view: its
// pending callbacks are dropped and widgets still held by a script become
// inert.
class lua_desktop
{
public:
  lua_desktop (lua_runtime &runtime, lua_desktop_host host);
  ~lua_desktop ();
  lua_desktop (const lua_desktop &) = delete;

  void show_view (const std::string &name);
  void selection_changed ();
  void image_loaded (version_id image);
  void hovered ();

  struct session;

private:
  std::shared_ptr<session> data;
};
}
