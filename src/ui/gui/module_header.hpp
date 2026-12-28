/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ui/gtk_ffi.hpp"
#include "ui/gui/settings.hpp"
#include <span>

namespace dt
{
inline const setting<bool> single_module{
  "darkroom/ui", "single_module",
  N_ ("expand a single processing module at a time"), true
};
inline const setting<bool> group_only{
  "darkroom/ui", "single_module_group_only",
  N_ ("only collapse modules in current group"), true
};
inline const setting<bool> activate_expand{
  "darkroom/ui", "activate_expand",
  N_ ("expand the module when it is activated, and collapse it when "
      "disabled")
};
inline const setting<bool> scroll_to_module{
  "darkroom/ui", "scroll_to_module",
  N_ ("scroll processing modules to the top when expanded"), true
};
inline const setting<bool> rename_new{
  "darkroom/ui", "rename_new_instance",
  N_ ("prompt for name on addition of new instance")
};
inline const setting<bool> automatic_name{
  "darkroom/ui", "auto_module_name_update",
  N_ ("automatically update module name"), true
};
inline const setting<bool> module_warnings{
  "plugins/darkroom", "show_warnings", N_ ("show warning messages"), true
};

struct module_header
{
  GtkWidget *heading, *menu;
  GtkWidget *instances, *reset, *mask, *warning, *entry;
  void rename (const std::string &name) const;
  void update (const std::string &name, bool masked, const char *notice) const;
};

module_header add_module_header (GtkWidget *heading, GtkWidget *menu,
                                 std::function<void ()> instances,
                                 std::function<void ()> reset,
                                 std::function<void ()> automatic,
                                 std::function<void ()> rename,
                                 std::function<void (std::string)> accept);
void scroll_to_header (GtkWidget *heading);
GtkWidget *module_field (GtkWidget *root, std::string_view key);
struct panel_content;
panel_content project_fields (GtkWidget *root,
                              std::span<const std::string> keys);

}
