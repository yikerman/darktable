/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/desktop/theme.h"
#include "ui/bauhaus/controls.h"
#include "ui/gui/workspace.hpp"

#include <fstream>

using namespace dt;

static void
_load (GtkWidget *widget, const theme_settings &settings)
{
  const auto error = apply_theme (gtk_widget_get_display (widget), settings);
  if (!error.empty ())
    g_error ("theme rejected: %s", error.c_str ());
  gtk_widget_queue_draw (widget);
  gtk_test_widget_wait_for_draw (widget);
}

static bool
_color (GtkWidget *widget, const char *expected)
{
  GdkRGBA actual, reference;
  gtk_widget_get_color (widget, &actual);
  gdk_rgba_parse (&reference, expected);
  return gdk_rgba_equal (&actual, &reference);
}

static void
_keys (const char *sequence, auto ready)
{
  const std::string command
      = std::string ("xdotool search --onlyvisible --name ^theme-test$ "
                     "windowfocus --sync key ")
        + sequence;
  int status;
  if (!g_spawn_command_line_sync (command.c_str (), nullptr, nullptr, &status,
                                  nullptr)
      || status)
    g_error ("cannot replay %s", sequence);
  const auto deadline = g_get_monotonic_time () + 2 * G_TIME_SPAN_SECOND;
  while (!ready () && g_get_monotonic_time () < deadline)
    {
      while (g_main_context_iteration (nullptr, false))
        {
        }
      g_usleep (1000);
    }
  if (!ready ())
    g_error ("key sequence did not reach its target: %s", sequence);
}

int
main ()
{
  gtk_init ();
  g_object_set (gtk_settings_get_default (), "gtk-font-name", "Sans 15",
                "gtk-enable-animations", FALSE, nullptr);
  auto *window = GTK_WINDOW (gtk_window_new ());
  auto *root = GTK_WIDGET (window);
  gtk_window_set_decorated (window, false);
  gtk_window_set_title (window, "theme-test");
  gtk_window_set_default_size (window, 340, 340);
  auto *panel = gtk_box_new (GTK_ORIENTATION_VERTICAL, 6);
  const auto layout = show_workspace (window, panel);
  layout.show_sidebar (layout.left, false);
  layout.show_sidebar (layout.right, false);

  auto *header = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4);
  gtk_widget_add_css_class (panel, "module");
  gtk_widget_add_css_class (panel, "expanded");
  gtk_widget_add_css_class (header, "module-header");
  auto *icon = module_icon ("exposure");
  gtk_box_append (GTK_BOX (header), icon);
  gtk_box_append (GTK_BOX (header), gtk_label_new ("exposure"));
  gtk_box_append (GTK_BOX (panel), header);

  constexpr const char *label
      = "automatische Belichtungskorrektur für die Lichterwiederherstellung";
  int edits = 0;
  auto *slider = bauhaus::slider (label, { -18, 18, .1, 0, 3 }, 0.,
                                  [&] (drag_phase phase, double)
                                    {
                                      if (phase == drag_phase::end)
                                        ++edits;
                                    });
  auto *track = bauhaus::track (slider);
  auto *spin = GTK_WIDGET (bauhaus::entry (slider));
  auto *toggle = gtk_toggle_button_new_with_label ("preview");
  gtk_box_append (GTK_BOX (panel), slider);
  gtk_box_append (GTK_BOX (panel), toggle);
  gtk_window_present (window);

  constexpr const char *foreground[]{ "#f1f1f1", "#e2e2e2", "#d4d4d4",
                                      "#ffffff" };
  for (const auto p : { palette::grey, palette::dark, palette::darker,
                        palette::high_contrast })
    for (bool icons : { false, true })
      {
        _load (root, { .colors = p,
                       .icons = icons,
                       .compact = icons,
                       .rounded_headers = icons,
                       .highlight = accent::blue,
                       .focused = accent::green,
                       .expanded = accent::orange });
        if (!_color (root, foreground[static_cast<unsigned> (p)])
            || (gtk_widget_get_width (icon) > 0) != icons)
          return 1;
        if (gtk_widget_get_width (root) > 340
            || gtk_widget_get_width (track) < 200)
          return 2;
        auto *title
            = gtk_widget_get_first_child (gtk_widget_get_first_child (slider));
        if (!pango_layout_is_ellipsized (
                gtk_label_get_layout (GTK_LABEL (title))))
          return 3;
        gtk_test_accessible_assert_role (icon,
                                         GTK_ACCESSIBLE_ROLE_PRESENTATION);
        gtk_test_accessible_assert_role (track, GTK_ACCESSIBLE_ROLE_SLIDER);
        gtk_test_accessible_assert_property (
            track, GTK_ACCESSIBLE_PROPERTY_LABEL, label);
        gtk_test_accessible_assert_property (
            track, GTK_ACCESSIBLE_PROPERTY_VALUE_NOW, 0.);
        gtk_test_accessible_assert_property (
            spin, GTK_ACCESSIBLE_PROPERTY_LABEL, label);
      }

  if (edits)
    return 4;
  gtk_widget_grab_focus (track);
  _keys ("Right", [&] { return edits == 1; });
  gtk_test_accessible_assert_property (track,
                                       GTK_ACCESSIBLE_PROPERTY_VALUE_NOW, .1);
  _keys ("Tab", [&] { return gtk_window_get_focus (window) == toggle; });
  _keys (
      "space", [&]
        { return gtk_toggle_button_get_active (GTK_TOGGLE_BUTTON (toggle)); });
  gtk_test_accessible_assert_state (toggle, GTK_ACCESSIBLE_STATE_PRESSED,
                                    GTK_ACCESSIBLE_TRISTATE_TRUE);
  _keys ("shift+Tab", [&] { return gtk_window_get_focus (window) == track; });
  if (!gtk_widget_has_visible_focus (track) || !_color (track, "#9bd1ff"))
    return 5;
  gtk_widget_set_sensitive (slider, false);
  gtk_test_accessible_assert_state (track, GTK_ACCESSIBLE_STATE_DISABLED,
                                    true);
  if (!_color (track, "#b9b9b9"))
    return 6;
  gtk_widget_set_sensitive (slider, true);
  gtk_test_accessible_assert_state (track, GTK_ACCESSIBLE_STATE_DISABLED,
                                    false);

  const auto custom
      = std::filesystem::path (g_get_tmp_dir ()) / "custom style.css";
  std::ofstream (custom) << "window {color: #ff0088;}";
  _load (root, { .stylesheet = custom });
  if (!_color (root, "#ff0088"))
    return 7;
  std::ofstream (custom) << "window { invalid-color: blue; }";
  if (apply_theme (gtk_widget_get_display (root), { .stylesheet = custom })
          .empty ()
      || !_color (root, "#ff0088"))
    return 8;
  _load (root, {});
  if (!_color (root, "#f1f1f1") || edits != 1)
    return 9;
  gtk_window_destroy (window);
}
