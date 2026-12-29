/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/interpolation.h"
#include "ui/gui/desktop/dialogs.h"

#include <functional>
#include <glib/gi18n.h>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string_view>
#include <variant>

namespace dt
{
class desk;
class settings_store;

struct setting_choice
{
  int value;
  const char *label;
  std::string_view key{};
};

enum class welcome_page
{
  workflow,
  directory,
  catalog,
  hover,
  scrolling,
  theme
};

// one value of the desktop, declared once. T is bool, int, double or
// std::string
template <typename T> struct setting
{
  const char *group, *key, *label;
  T initial{};
  T minimum{}, maximum{};                // of numbers
  std::vector<setting_choice> choices{}; // of an int
  std::optional<file_choice> path{};     // of a string
  std::optional<welcome_page> first_run{};
};

extern const setting<int> warp_interpolator, scaling_interpolator;
interpolation_filters preferred_filters (const settings_store &settings);

inline const setting<bool> allow_editing_crop{
  "plugins/darkroom/rawprepare", "allow_editing_crop",
  N_ ("allow editing raw cropping boundaries")
};

inline const setting<bool> sidebar_scroll_default{
  .group = "darkroom/ui",
  .key = "sidebar_scroll_default",
  .label = N_ ("mouse wheel scrolls modules side panel by default"),
  .first_run = welcome_page::scrolling
};

using any_setting
    = std::variant<const setting<bool> *, const setting<int> *,
                   const setting<double> *, const setting<std::string> *>;

// a section of the preferences
struct settings_spec
{
  const char *name, *label;
  std::vector<any_setting> values;
  // make the values take effect, at start and after a change. throw to refuse
  // them
  std::function<void (desk &)> apply{};
  std::function<void (desk &, GtkBox *)> controls{};
};

// the settings file. a value that is missing or invalid reads as its default
class settings_store
{
public:
  explicit settings_store (std::filesystem::path file);
  ~settings_store ();
  settings_store (const settings_store &) = delete;

  template <typename T> T get (const setting<T> &s) const;
  template <typename T>
  void set (const setting<T> &s, T value); // throws if out of range

  // state without a declaration, such as the layout
  std::string text (const std::string &group, const std::string &key,
                    const std::string &initial = {}) const;
  std::map<std::string, std::string> entries (const std::string &group) const;
  // every value, to undo a change that was refused
  struct snapshot;
  std::shared_ptr<const snapshot> capture () const;
  void restore (const snapshot &before);
  void set_text (const std::string &group, const std::string &key,
                 const std::string &value);
  // GROUP/KEY=VALUE for this run only
  void override (std::string_view assignment);

  // write what changed here. another process can have saved the rest
  void save ();
  // the final write can outlive this store
  std::function<void ()> final_save ();
  const std::filesystem::path &
  file () const
  {
    return path;
  }
  // why the file could not be read. it is kept until something is saved
  const std::string &
  problem () const
  {
    return failure;
  }

private:
  using name = std::pair<std::string, std::string>;
  std::optional<std::string> raw (const char *group, const char *key) const;

  std::filesystem::path path;
  std::map<name, std::string> values, overrides;
  std::set<name> changed;
  std::string failure;
};
}
