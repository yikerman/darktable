/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ui/gui/settings.hpp"

namespace dt
{
enum class panel_side
{
  left,
  right,
  bottom
};

// built when it is first expanded in a view, and dropped before that view is
// left. what must outlive the visit belongs in settings or in a service
struct panel_instance
{
  GtkWidget *widget;
  std::shared_ptr<void> owner{}; // dropped after the widget
  std::function<void ()>
      update{}; // the collection, selection or current photograph changed
  std::function<void ()> reset{};
};

struct panel_spec
{
  const char *name, *label;
  std::vector<std::string> views; // empty for all
  panel_side side;
  int position; // initial order, lower first
  std::function<panel_instance (desk &)> build;
  bool expanded = true, shown = true; // initially
  bool heading = true;                // without one it is always expanded
  const char *help = nullptr;         // below the root of the user manual
};

// the panels of the current view. their arrangement is remembered per view
class panel_host
{
public:
  using handle = std::shared_ptr<const panel_spec>;

  // boxes are borrowed, by panel_side
  panel_host (desk &owner, settings_store &store,
              std::array<GtkBox *, 3> sides);
  ~panel_host ();
  panel_host (const panel_host &) = delete;

  // offered until the handle is dropped, also in the view on screen
  [[nodiscard]] handle add (panel_spec spec);
  void open (const std::string &view);
  void close (); // drop every widget
  void update ();

  bool reveal (std::string_view name); // show and expand it
  void show (std::string_view name, bool visible);
  void expand (std::string_view name, bool expanded);
  void move (std::string_view name,
             int delta); // among the visible ones of its side
  void reset ();         // the arrangement of this view
  GtkWidget *widget (std::string_view name) const; // empty until it is built
  // of the current view, in order
  struct entry
  {
    handle spec;
    bool shown, expanded;
  };
  std::vector<entry> entries () const;
  bool populated (panel_side side) const;

private:
  struct mounted;
  void arrange ();
  void build (mounted &panel);
  void menu (const std::string &name, GtkWidget *button);
  mounted *find (std::string_view name) const;
  void store () const;

  desk &owner;
  settings_store &settings;
  std::array<GtkBox *, 3> sides;
  std::vector<std::weak_ptr<const panel_spec>> specs;
  std::vector<std::unique_ptr<mounted>> panels;
  std::string view;
};
}
