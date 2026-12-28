/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "codecs/camera_facts.h"
#include "ui/dtgtk/paint.hpp"

#include <functional>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace dt
{
class catalog_store;
class settings_store;
enum class pixel_workflow;

struct quick_control
{
  std::string operation, key; // empty key for on-off
  const char *label () const; // null for an unavailable control
  bool operator== (const quick_control &) const = default;
};

struct module_group
{
  std::string name, icon;
  std::set<std::string, std::less<>> modules{};
  bool operator== (const module_group &) const = default;
};

enum class module_view
{
  quick = -2,
  all = -1,
  active = 0
};
using module_tab = std::variant<module_view, std::size_t>; // or a group index

struct module_layout
{
  bool search = true, quick = true, history = false;
  std::vector<quick_control> controls{};
  std::vector<module_group> groups{};
  bool automatic = false;
  std::vector<fact_condition> conditions{};

  bool visible (module_tab tab, std::string_view operation, bool enabled,
                bool in_history, const std::string &query = {},
                const std::string &instance_name = {}) const;
  bool operator== (const module_layout &) const = default;
};

painter module_group_icon (const std::string &icon);

class module_layouts
{
public:
  static constexpr auto kind = "modulegroups";
  module_layouts (catalog_store &store, settings_store &settings);

  const std::string &
  selected () const
  {
    return current;
  }
  const module_layout &
  active () const
  {
    return layouts.at (current);
  }
  const auto &
  entries () const
  {
    return layouts;
  }
  const auto &
  builtins () const
  {
    return shipped;
  }
  std::string capture () const;
  void apply (const std::string &value);
  void select (const std::string &name);
  void refresh_workflow ();
  void auto_apply (const metadata_fields &facts);
  void modify (module_layout layout);
  module_tab tab () const;
  void show (module_tab tab);

  // unmapping receiver closes the editor before the host goes away
  GtkWindow *manage (GtkWidget *receiver, std::function<void ()> changed);

private:
  struct editor;
  catalog_store &store;
  settings_store &settings;
  pixel_workflow workflow;
  std::map<std::string, module_layout> layouts;
  std::map<std::string, std::string> shipped;
  std::string current;
  void save (const std::string &name, const module_layout &layout,
             const std::string &replace = {});
  void erase (const std::string &name);
};
}
