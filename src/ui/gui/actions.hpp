/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "catalog/browse.h"
#include "session/input_devices.hpp"
#include "ui/dtgtk/paint.hpp"

#include <functional>
#include <gtk/gtk.h>
#include <memory>
#include <span>

namespace dt
{
class desk;

// the targets are fixed when the user acts, before any question is asked
struct action_call
{
  desk &host;
  browse_targets photos;
  std::optional<instance_id> module{};
};

struct accelerator
{
  guint key; // lowercase
  GdkModifierType modifiers{};
  bool operator== (const accelerator &) const = default;
};

enum class action_place
{
  toolbar,
  toolbar_end,
  footer,
  footer_center,
  footer_end,
  menu,
  module
}; // module is the menu in the header of each module

struct action_spec
{
  std::string name;  // stable, bindings and scripts refer to it
  std::string label; // translated by the display
  std::function<void (const action_call &)> run;
  std::vector<std::string> views{}; // empty for all
  std::vector<accelerator> keys{};  // initial bindings
  std::optional<action_place> place{};
  int position = 0;
  std::function<bool (const action_call &)> enabled{};
  std::function<bool (desk &)> active{}; // makes it a switch

  painter icon{};
  std::function<GtkWidget *(desk &)>
      options{}; // secondary press on a toolbar button

  std::function<void (desk &)> release{};

  bool available (std::string_view view) const;
};

enum class shortcut_effect
{
  activate,
  edit,
  up,
  down,
  reset,
  top,
  bottom,
  set,
  toggle,
  on,
  off,
  focus,
  boost,
  reduce,
  raise,
  lower,
  right,
  left
};

struct shortcut_target
{
  // a command name, field key or panel element within an operation
  std::string name;
  std::string operation{};
  shortcut_effect effect = shortcut_effect::activate;
  int instance = 0; // zero follows preferences, negative counts from the end
  double speed = 1;
  bool operator== (const shortcut_target &) const = default;
};

struct panel_element
{
  enum class kind
  {
    slider,
    dropdown,
    button,
    toggle,
    tab,
    graph,
    passive
  };
  const char *key, *label;
  kind type;
  std::span<const shortcut_effect> effects{};
  shortcut_effect movement = shortcut_effect::activate;
  bool (*fallback) (shortcut_target &, unsigned) = nullptr;

  const char *type_name () const;

  static std::span<const panel_element> list (std::string_view operation);
  static const panel_element *find (const shortcut_target &target);
};

struct operation_values;
struct graph_control
{
  std::function<const panel_element &()> pointed;
  std::function<std::string (operation_values &, const shortcut_target &,
                             double)>
      adjust;
};

struct shortcut
{
  inputs::control input;
  shortcut_target target;
  bool disabled = false;
  bool operator== (const shortcut &) const = default;
};
using shortcut_set = std::vector<shortcut>;

std::string write_shortcuts (const shortcut_set &bindings);
shortcut_set read_shortcuts (const std::string &text);

// the parts add theirs at start, scripts and styles come and go
class action_list
{
public:
  using handle = std::shared_ptr<const action_spec>;
  // listed until the handle is dropped. a name can be used once
  [[nodiscard]] handle add (action_spec spec);
  handle find (std::string_view name) const;
  // by position, then in the order they were added
  std::vector<handle> list (std::string_view view,
                            std::optional<action_place> place = {}) const;
  // an action of the current view goes before one of all views
  handle match (accelerator input, std::string_view view) const;

  std::vector<handle> all () const;
  shortcut_set bindings () const;
  std::optional<shortcut> lookup (inputs::control input,
                                  std::string_view view) const;
  std::optional<accelerator> first_key (std::string_view action,
                                        std::string_view view) const;
  shortcut_set conflicts (const shortcut &next) const;
  void validate (const shortcut_set &changes, bool importing) const;
  const shortcut_set &
  changes () const
  {
    return custom;
  }
  void replace (shortcut_set changes, bool defaults);
  shortcut_set assign (const shortcut &next) const;
  shortcut_set remove (const shortcut &old) const;
  std::function<bool (inputs::event)> dispatch{};
  std::function<void ()> cancel{};
  std::function<bool (GdkEvent *)> capture{};
  std::function<void ()> changed{};

private:
  bool overlaps (const shortcut &a, const shortcut &b) const;
  bool available (const shortcut_target &target, std::string_view view) const;
  std::vector<std::weak_ptr<const action_spec>> entries;
  shortcut_set custom;
  bool load_defaults = true;
};
}
