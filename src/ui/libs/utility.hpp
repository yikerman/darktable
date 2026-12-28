/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ui/gui/settings.hpp"
#include "ui/gui/workspace.hpp"

namespace dt
{
settings_spec workspace_preferences ();

// values are canonical text in saved_settings, keyed by kind across views
struct panel_presets
{
  const char *kind;
  std::function<std::string ()> capture;
  std::function<void (const std::string &)> apply;
  std::map<std::string, std::string> builtins{};
  std::function<void ()> manage{};
  std::function<bool ()> can_store{};
  std::map<std::string, std::string> fallbacks{};
};

// built on first expansion or menu use, dropped before the view is left
struct panel_instance
{
  GtkWidget *widget;
  std::shared_ptr<void> owner{}; // dropped after the widget
  std::function<void ()>
      update{}; // the collection, selection or current photograph changed
  std::function<void ()> reset{};
  panel_presets presets{};
  std::function<void ()> display{};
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
  bool resettable = false; // the header exists before the lazy panel is built
  panel_slot slot = panel_slot::middle;
  const char *help = nullptr;         // below the root of the user manual
  std::function<void (desk &)> preferences{};
  std::vector<std::string> optional_views{}; // available but initially hidden
};

// the panels of the current view. their arrangement is remembered per view
class panel_host
{
public:
  using handle = std::shared_ptr<const panel_spec>;

  // boxes are borrowed from the window
  panel_host (desk &owner, settings_store &store, workspace shell);
  ~panel_host ();
  panel_host (const panel_host &) = delete;

  // offered until the handle is dropped, also in the view on screen
  [[nodiscard]] handle add (panel_spec spec);
  void open (const std::string &view);
  void close (); // drop every widget
  void update ();
  void display ();

  bool reveal (std::string_view name); // show and expand it
  void show (std::string_view name, bool visible);
  void expand (std::string_view name, bool expanded);
  void menu (const std::string &name, GtkWidget *button,
             panel_presets presets = {});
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
  void configure ();
  bool populated (panel_side side) const;

private:
  struct mounted;
  void toggle (const std::string &name, GdkModifierType mods);
  void place (mounted &panel, panel_side side, mounted *before);
  void drag (mounted &panel, GtkWidget *header);
  void arrange ();
  void build (mounted &panel);
  mounted *find (std::string_view name) const;
  void store () const;

  desk &owner;
  settings_store &settings;
  workspace shell;

  std::vector<std::weak_ptr<const panel_spec>> specs;
  std::vector<std::unique_ptr<mounted>> panels;
  std::string view;
  std::map<std::string, std::string> last_preset;
};
}
