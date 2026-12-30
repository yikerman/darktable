/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <filesystem>
#include <functional>
#include <gtk/gtk.h>
#include <optional>
#include <string>
#include <vector>

namespace dt
{
struct menu_action
{
  std::string label;
  std::function<void ()> activate;
  std::optional<bool> selected{}; // radio choices in the same menu
  bool section = false;
  std::vector<std::string> path{};
  std::optional<bool> checked{}; // independent of radio choices
};

// the receiver owns one pending interaction. capture action targets by value
// and cancel on rebinding. unmapping also revokes the continuation.
void cancel_dialog (GtkWidget *receiver);
GtkPopover *popup_menu (GtkWidget *receiver, std::vector<menu_action> actions,
                        const GdkRectangle *point = nullptr);
void set_menu_actions (GtkPopover *popup, std::vector<menu_action> actions);
void ask (GtkWidget *receiver, const char *message,
          std::vector<menu_action> answers,
          std::function<void ()> dismissed = {});
// the last answer is the default and is also sent on close
void ask_batch (GtkWidget *receiver, const char *title, const char *message,
                std::vector<std::string> labels,
                std::function<void (std::size_t, bool)> reply);
void confirm (GtkWidget *receiver, const char *title, const char *message,
              std::function<void ()> yes);

enum class file_choice
{
  open,
  open_many,
  folder,
  save
};

struct file_reply
{
  // both fields empty means the user dismissed the chooser
  std::vector<std::filesystem::path> paths;
  std::string error;
};

struct file_filter
{
  const char *name = nullptr;
  std::vector<const char *> suffixes{};
  std::filesystem::path folder{};
};

void choose_files (GtkWidget *receiver, file_choice choice, const char *title,
                   std::function<void (file_reply)> respond,
                   const std::filesystem::path &initial = {},
                   const file_filter &filter = {});
}
