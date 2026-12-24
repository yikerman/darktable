/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "gui/workspace.hpp"

#include <utility>

namespace dt
{
GtkWindow *open_window(GtkApplication *app, const char *title)
{
  auto *window = GTK_WINDOW(gtk_application_window_new(app));
  gtk_window_set_title(window, title);
  gtk_window_set_default_size(window, 1024, 720);
  return window;
}

static GtkWidget *_sidebar(GtkBox *panels)
{
  auto *scroll = GTK_SCROLLED_WINDOW(gtk_scrolled_window_new());
  gtk_scrolled_window_set_policy(scroll, GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_min_content_width(scroll, 220);
  gtk_scrolled_window_set_child(scroll, GTK_WIDGET(panels));
  gtk_widget_add_css_class(GTK_WIDGET(scroll), "sidebar");
  return GTK_WIDGET(scroll);
}

workspace show_workspace(GtkWindow *window, GtkWidget *center)
{
  auto *layout = GTK_BOX(gtk_box_new(GTK_ORIENTATION_VERTICAL, 0));
  auto *top = GTK_BOX(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6));
  auto *bottom = GTK_BOX(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6));
  auto *left = GTK_BOX(gtk_box_new(GTK_ORIENTATION_VERTICAL, 4));
  auto *right = GTK_BOX(gtk_box_new(GTK_ORIENTATION_VERTICAL, 4));
  auto *outer = GTK_PANED(gtk_paned_new(GTK_ORIENTATION_HORIZONTAL));
  auto *inner = GTK_PANED(gtk_paned_new(GTK_ORIENTATION_HORIZONTAL));
  gtk_paned_set_start_child(outer, _sidebar(left));
  gtk_paned_set_resize_start_child(outer, false);
  gtk_paned_set_shrink_start_child(outer, false);
  gtk_paned_set_end_child(outer, GTK_WIDGET(inner));
  gtk_paned_set_start_child(inner, center);
  gtk_paned_set_end_child(inner, _sidebar(right));
  gtk_paned_set_resize_end_child(inner, false);
  gtk_paned_set_shrink_end_child(inner, false);
  gtk_widget_set_vexpand(GTK_WIDGET(outer), true);
  gtk_widget_set_hexpand(center, true);
  gtk_widget_set_focusable(center, true);
  gtk_widget_add_css_class(GTK_WIDGET(top), "toolbar");
  gtk_box_append(layout, GTK_WIDGET(top));
  gtk_box_append(layout, GTK_WIDGET(outer));
  gtk_box_append(layout, GTK_WIDGET(bottom));
  gtk_window_set_child(window, GTK_WIDGET(layout));
  gtk_widget_grab_focus(center);
  return {top, left, right, bottom, center};
}

void workspace::show_sidebar(GtkBox *side, bool visible) const
{
  auto *scroll = gtk_widget_get_ancestor(GTK_WIDGET(side), GTK_TYPE_SCROLLED_WINDOW);
  if(!visible)
  {
    auto *focus = gtk_root_get_focus(gtk_widget_get_root(center));
    if(focus && gtk_widget_is_ancestor(focus, scroll)) gtk_widget_grab_focus(center);
  }
  gtk_widget_set_visible(scroll, visible);
}

void move_panel(GtkWidget *panel, GtkBox *destination)
{
  auto *from = GTK_BOX(gtk_widget_get_parent(panel));
  if(from == destination) return;
  auto *focus = gtk_root_get_focus(gtk_widget_get_root(panel));
  const bool restore = focus && (panel == focus || gtk_widget_is_ancestor(focus, panel));
  g_object_ref(panel);
  gtk_box_remove(from, panel);
  gtk_box_append(destination, panel);
  g_object_unref(panel);
  if(restore) gtk_widget_grab_focus(focus);
}

void next_frame(GtkWidget *receiver, std::function<void()> run)
{
  using callback = std::function<void()>;
  gtk_widget_add_tick_callback(receiver,
    [](GtkWidget *, GdkFrameClock *, gpointer data) -> gboolean {
      (*static_cast<callback *>(data))();
      return G_SOURCE_REMOVE;
    }, new callback(std::move(run)), [](gpointer data) { delete static_cast<callback *>(data); });
}
}
