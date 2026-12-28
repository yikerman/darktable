/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ui/gtk_ffi.hpp"
#include "ui/gui/settings.hpp"
#include "ui/libs/modulegroups.hpp"

namespace dt
{
inline const setting<bool> ask_discard{
  "storage", "ask_before_discard", N_ ("ask before discarding history stack"),
  true
};

class history_panel
{
public:
  history_panel (GtkBox *page, const std::shared_ptr<bound_image> &image,
                 const module_hooks &hooks,
                 std::function<void (instance_id)> focus,
                 std::function<void (const color_panel &)> colors);
  void refresh ();

private:
  struct row
  {
    valid_edit root;
    GtkToggleButton *select, *compare;
    gtk::connection link;
  };
  std::weak_ptr<bound_image> image;
  const module_hooks &hooks;
  std::function<void (instance_id)> focus;
  std::function<void (const color_panel &)> colors;
  GtkBox *list;
  GtkScrolledWindow *scroll;
  std::vector<row> rows;
  gtk::connections links;
};
}
