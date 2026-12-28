/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <cstdint>
#include <functional>
#include <gtk/gtk.h>
#include <map>
#include <string>
#include <vector>

namespace dt
{
enum class severity
{
  note,
  warning,
  error
};

struct message
{
  std::int64_t time; // seconds since the epoch
  severity level;
  std::string text;
};

// a problem that lasts until its cause is gone
struct condition
{
  std::string text, answer{}; // the label of the button that calls resolve
  std::function<void ()> resolve{};
};

class message_log
{
public:
  void post (std::string text, severity level = severity::note);
  // an empty text clears it. changes are part of the history
  void set_condition (const std::string &name, condition state);
  const std::vector<message> &
  history () const
  {
    return messages;
  }
  const std::map<std::string, condition> &
  conditions () const
  {
    return standing;
  }
  std::function<void (bool added)> changed{};

private:
  std::vector<message> messages;
  std::map<std::string, condition> standing;
};

// the last message, for a while, and every condition. a click shows the
// history
GtkWidget *message_bar (message_log &log, GtkBox *footer);
void show_messages (GtkWindow *parent, const message_log &log);
}
