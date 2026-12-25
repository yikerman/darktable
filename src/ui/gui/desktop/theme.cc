/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/desktop/theme.h"

#include <mutex>

extern "C" void dt_theme_register_resource ();

namespace dt
{
static void
_diagnostic (GtkCssProvider *, GtkCssSection *section, GError *error,
             std::string *message)
{
  if (!message->empty ())
    return;
  char *location = gtk_css_section_to_string (section);
  *message = std::string (location) + ": " + error->message;
  g_free (location);
}

static std::string
_css (const theme_settings &settings)
{
  static constexpr const char *palette_files[]{ "grey", "dark", "darker",
                                                "high-contrast" };
  static constexpr const char *colors[]{ "transparent", "#f4f4f4", "#171717",
                                         "#9ee39b",     "#9bd1ff", "#ffdc71",
                                         "#ffad73" };
  std::string css;
  auto include = [&] (const char *name)
    {
      css += "@import url(\"resource:///org/darktable/themes/";
      css += name;
      css += ".css\");\n";
    };
  include ("base");
  include (palette_files[static_cast<unsigned> (settings.colors)]);
  if (settings.icons)
    include ("icons");

  css += ":root {";
  const auto variable = [&] (const char *key, const char *value)
    {
      css += key;
      css += ": ";
      css += value;
      css += ";";
    };
  if (settings.highlight != accent::none)
    variable ("--dt-accent",
              colors[static_cast<unsigned> (settings.highlight)]);
  if (settings.compact)
    variable ("--dt-space", "0.15em");
  if (settings.rounded_headers)
    variable ("--dt-radius", "0.65em");
  variable ("--dt-expanded",
            colors[static_cast<unsigned> (settings.expanded)]);
  if (settings.focused != accent::none)
    variable ("--dt-focused",
              colors[static_cast<unsigned> (settings.focused)]);
  css += "}\n";
  return css;
}

std::string
apply_theme (GdkDisplay *display, const theme_settings &settings)
{
  static std::once_flag resources;
  std::call_once (resources, dt_theme_register_resource);
  constexpr char key[] = "dt-theme";
  auto *provider = gtk_css_provider_new ();
  std::string message;
  const auto handler = g_signal_connect (provider, "parsing-error",
                                         G_CALLBACK (_diagnostic), &message);
  auto css = _css (settings);
  if (!settings.stylesheet.empty ())
    {
      auto *file = g_file_new_for_path (settings.stylesheet.c_str ());
      char *uri = g_file_get_uri (file);
      css += std::string ("@import url(\"") + uri + "\");\n";
      g_free (uri);
      g_object_unref (file);
    }
  gtk_css_provider_load_from_string (provider, css.c_str ());
  g_signal_handler_disconnect (provider, handler);
  if (!message.empty ())
    {
      g_object_unref (provider);
      return message;
    }

  if (auto *previous = g_object_get_data (G_OBJECT (display), key))
    gtk_style_context_remove_provider_for_display (
        display, GTK_STYLE_PROVIDER (previous));
  gtk_style_context_add_provider_for_display (
      display, GTK_STYLE_PROVIDER (provider),
      GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
  g_object_set_data_full (G_OBJECT (display), key, provider, g_object_unref);
  return {};
}

GtkWidget *
module_icon (const char *operation)
{
  auto *icon = GTK_WIDGET (g_object_new (
      GTK_TYPE_BOX, "accessible-role", GTK_ACCESSIBLE_ROLE_PRESENTATION,
      "can-target", false, "valign", GTK_ALIGN_CENTER, nullptr));
  gtk_widget_set_name (icon, operation);
  gtk_widget_add_css_class (icon, "module-icon");
  return icon;
}
}
