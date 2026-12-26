/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "catalog/browse.h"
#include "ui/dtgtk/paint.hpp"

#include <functional>
#include <gtk/gtk.h>
#include <memory>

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

  bool available (std::string_view view) const;
};

struct key_binding
{
  accelerator input;
  std::string action;
};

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

  // starts with the keys of the actions. a shortcut editor can change it
  std::vector<key_binding> bindings;
  std::function<void ()> changed{};

private:
  std::vector<std::weak_ptr<const action_spec>> entries;
};
}
