/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/desktop/theme.h"
#include "ui/gtk_ffi.hpp"

#include <cmath>
#include <mutex>
#include <unordered_map>

extern "C" void dt_theme_register_resource ();

namespace dt
{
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
  struct installed
  {
    gtk::owned<GtkCssProvider> provider;
  };
  gtk::owned<GtkCssProvider> provider (gtk_css_provider_new ());
  std::string message;
  auto diagnostics = gtk::connect (
      provider.get (), "parsing-error",
      [&] (GtkCssProvider *, GtkCssSection *section, GError *error)
        {
          if (!message.empty ())
            return;
          g_autofree char *location = gtk_css_section_to_string (section);
          message = std::string (location) + ": " + error->message;
        });
  auto css = _css (settings);
  if (!settings.stylesheet.empty ())
    {
      auto *file = g_file_new_for_path (settings.stylesheet.c_str ());
      char *uri = g_file_get_uri (file);
      css += std::string ("@import url(\"") + uri + "\");\n";
      g_free (uri);
      g_object_unref (file);
    }
  gtk_css_provider_load_from_string (provider.get (), css.c_str ());
  diagnostics = {};
  if (!message.empty ())
    return message;

  if (const auto *previous = gtk::attached<installed> (display))
    gtk_style_context_remove_provider_for_display (
        display, GTK_STYLE_PROVIDER (previous->provider.get ()));
  gtk_style_context_add_provider_for_display (
      display, GTK_STYLE_PROVIDER (provider.get ()),
      GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
  gtk::attach<installed> (display, std::move (provider));
  return {};
}

namespace
{
// opacity leaves a mapped black popup on X11. decline the query instead,
// without changing has-tooltip, which text and markup setters also write
struct hidden_tooltips
{
  std::unordered_map<GtkWidget *, gtk::connection> handlers;
  gtk::widget_hook mapped, unmapped;

  void
  block (GtkWidget *widget)
  {
    const auto decline = [] (GtkWidget *self)
      {
        g_signal_stop_emission_by_name (self, "query-tooltip");
        return false;
      };
    handlers.emplace (widget, gtk::connect (widget, "query-tooltip", decline));
  }

  void
  existing (GtkWidget *widget)
  {
    if (!gtk_widget_get_mapped (widget))
      return;
    block (widget);
    for (auto *child = gtk_widget_get_first_child (widget); child;
         child = gtk_widget_get_next_sibling (child))
      existing (child);
  }

  explicit hidden_tooltips (GdkDisplay *display)
      : mapped ("map",
                [this, display] (GtkWidget *widget)
                  {
                    if (gtk_widget_get_display (widget) == display)
                      block (widget);
                  }),
        unmapped ("unmap",
                  [this] (GtkWidget *widget) { handlers.erase (widget); })
  {
  }
};
}

bool
tooltips_enabled (GtkWidget *widget)
{
  return !gtk::attached<hidden_tooltips> (gtk_widget_get_display (widget));
}

void
set_tooltips_enabled (GtkWidget *widget, bool enabled)
{
  if (tooltips_enabled (widget) == enabled)
    return;
  auto *display = gtk_widget_get_display (widget);
  hidden_tooltips *filter = nullptr;
  if (enabled)
    gtk::detach<hidden_tooltips> (display);
  else
    filter = &gtk::attach<hidden_tooltips> (display, display);

  // GTK 4.24 only refreshes the queried window and can discard a query
  // made during a key press. let the event finish first
  struct refresh
  {
    gtk::source pending;
  };
  g_autoptr (GList) windows = gtk_window_list_toplevels ();
  for (auto *item = windows; item; item = item->next)
    {
      auto *window = GTK_WIDGET (item->data);
      if (gtk_widget_get_display (window) != display
          || !gtk_widget_get_mapped (window))
        continue;
      if (filter)
        filter->existing (window);
      gtk::attach<refresh> (
          window,
          gtk::idle ([window] { gtk_widget_trigger_tooltip_query (window); }));
    }
}

const char *
seasonal_logo_resource ()
{
  g_autoptr (GDateTime) now = g_date_time_new_now_local ();
  int y, m, d;
  g_date_time_get_ymd (now, &y, &m, &d);
  if ((m == 10 && d == 31) || (m == 11 && d == 1))
    return "/org/darktable/themes/idbutton-1.svg";
  if (m == 12 && d >= 24)
    return "/org/darktable/themes/idbutton-2.svg";
  // western Easter, src/common/utility.c:475
  const int a = y % 19, b = y / 100, c = y % 100, f = (b + 8) / 25;
  const int h = (19 * a + b - b / 4 - (b - f + 1) / 3 + 15) % 30;
  const int l = (32 + 2 * (b % 4) + 2 * (c / 4) - h - c % 4) % 7;
  const int date = h + l - 7 * ((a + 11 * h + 22 * l) / 451) + 114;
  g_autoptr (GDateTime) easter
      = g_date_time_new_local (y, date / 31, date % 31 + 1, 0, 0, 0);
  if (std::abs (g_date_time_difference (now, easter)) <= 2 * G_TIME_SPAN_DAY)
    return "/org/darktable/themes/idbutton-3.svg";
  return "/org/darktable/themes/idbutton.svg";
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
