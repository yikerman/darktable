/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <gtk/gtk.h>

#include <filesystem>
#include <string>

namespace dt
{
enum class palette
{
  grey,
  dark,
  darker,
  high_contrast
};
enum class accent
{
  none,
  light,
  dark,
  green,
  blue,
  yellow,
  orange
};

struct theme_settings
{
  palette colors = palette::grey;
  bool icons = false, compact = false, rounded_headers = false;
  accent highlight = accent::none, focused = accent::none,
         expanded = accent::none;
  std::filesystem::path stylesheet{};
};

// on a CSS diagnostic, keep the previous theme and return the diagnostic
[[nodiscard]] std::string apply_theme (GdkDisplay *display,
                                       const theme_settings &settings = {});
// custom query handlers can run before the display's default tooltip filter
bool tooltips_enabled (GtkWidget *widget);
void set_tooltips_enabled (GtkWidget *widget, bool enabled);
const char *seasonal_logo_resource ();
GtkWidget *module_icon (const char *operation);
}
