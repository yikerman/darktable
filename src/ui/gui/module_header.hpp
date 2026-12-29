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

inline const setting<int> header_buttons{
  "darkroom/ui",
  "hide_header_buttons",
  N_ ("show right-side buttons in processing module headers"),
  0,
  0,
  7,
  { { 0, N_ ("always"), "always" },
    { 1, N_ ("active"), "active" },
    { 2, N_ ("dim"), "dim" },
    { 3, N_ ("auto"), "auto" },
    { 4, N_ ("fade"), "fade" },
    { 5, N_ ("fit"), "fit" },
    { 6, N_ ("smooth"), "smooth" },
    { 7, N_ ("glide"), "glide" } }
};

struct preset_scroll
{
  gint64 last = 0;
  int previous = 0;

  int step (double dx, double dy, bool smooth, gint64 now);
};

void bind_preset_button (GtkWidget *button, std::function<void (int)> select);

struct module_header
{
  GtkWidget *heading, *menu;
  GtkWidget *instances, *reset, *warning, *entry;
  GtkLabel *title, *alias;
  bool reverse_single () const;
  void rename (const std::string &name) const;
  void update (const char *instance, GtkWidget *enabled, const char *notice,
               int buttons) const;
};

GtkWidget *add_module_header_buttons (GtkWidget *heading, GtkWidget *menu,
                                      std::function<void ()> reset,
                                      GtkWidget *multi = nullptr,
                                      std::function<void ()> automatic = {});
void update_module_header_buttons (GtkWidget *heading, int buttons);

module_header add_module_header (
    GtkWidget *heading, GtkWidget *menu, const char *title,
    std::function<void ()> secondary, std::function<void ()> instances,
    std::function<void ()> reset, std::function<void ()> automatic,
    std::function<void ()> rename, std::function<void (std::string)> accept);
void scroll_to_header (GtkWidget *heading);
struct panel_content;
panel_content project_fields (GtkWidget *root,
                              std::span<const std::string> keys);

}
