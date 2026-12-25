/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ui/gtk_ffi.hpp"
#include "ui/lua/desktop.hpp"

#include <map>
#include <string_view>

namespace dt::automation
{
struct widget_kind;

// one script widget. it keeps its GTK object alive until Lua collects it or
// the view closes, whichever is first.
struct widget_cell : std::enable_shared_from_this<widget_cell>
{
  const widget_kind &kind;
  GtkWidget *widget = nullptr;
  record state{};
  std::function<void (const char *signal)> fire;
  gtk::connections links{};
  std::map<std::string, GtkWidget *, std::less<>> parts{};

  widget_cell (const widget_kind &kind,
               std::function<void (const char *)> fire);
  ~widget_cell () { release (); }
  widget_cell (const widget_cell &) = delete;

  void release ();
  // name reaches the script
  void connect (GtkWidget *part, const char *gtk_signal, const char *name);
  GtkWidget *
  part (std::string_view name) const
  {
    const auto found = parts.find (name);
    return found == parts.end () ? nullptr : found->second;
  }
  GtkWidget *add_part (const char *name, GtkWidget *child);

  value get (const std::string &name) const;
  void set (const std::string &name, const value &v);
  void
  set_items (const std::vector<std::string> &items); // choices of a combobox
  void insert (widget_cell &child);
  void remove (widget_cell &child);
  void show (widget_cell &child); // the visible page of a stack
};

struct widget_property
{
  const char *name;
  value initial;
  void (*apply) (widget_cell &, const value &);
  value (*read) (const widget_cell &) = nullptr; // if the user can change it
};

struct widget_kind
{
  const char *name;
  void (*build) (widget_cell &);
  std::vector<widget_property> properties;
  std::vector<const char *> callbacks{};
  bool container = false;
};

std::span<const widget_kind> widget_kinds ();
}
