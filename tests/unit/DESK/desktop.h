/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ui/gui/view_router.hpp"
#include "ui/views/darkroom.hpp"

namespace dt::cases
{
// a desk past its first start, with every part of the test executable
struct desktop : private settings_store, public desk
{
  desktop (GtkApplication *app, const std::filesystem::path &catalog,
           const std::filesystem::path &config
           = std::filesystem::path (g_get_user_config_dir ()) / "darktable"
             / "desktop-gtk4.ini",
           std::function<void (settings_store &)> prepare = {})
      : settings_store (config),
        desk (app, { catalog, start (*this, prepare), desktop_parts () })
  {
  }

  using desk::settings;

private:
  static settings_store &
  start (settings_store &s,
         const std::function<void (settings_store &)> &prepare)
  {
    s.override ("ui/welcomed=1");
    s.override ("backup/days=0");
    if (prepare)
      prepare (s);
    return s;
  }
};
}
