/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "session/automation/commands.h"

struct lua_State;

namespace dt::automation
{
enum class message_kind
{
  text,
  error,
  log,
  toast,
  hint
};

struct lua_options
{
  std::filesystem::path config_dir{}, data_dir{}; // empty for the user's own
  std::function<void (message_kind, const std::string &)>
      message{};                 // standard output and error by default
};

// one interpreter thread per runtime. submissions, receivers and poll belong
// to the command owner. use service_options::wake to schedule polls and
// destroy the runtime before its command service
class lua_runtime
{
public:
  using receiver
      = std::function<void (bool succeeded, const std::string &result)>;

  lua_runtime (command_service &service, edit_events &events,
               lua_options options = {});
  ~lua_runtime ();
  lua_runtime (const lua_runtime &) = delete;

  void run_string (const std::string &code, receiver done = {});
  void run_file (const std::filesystem::path &script,
                 const std::vector<std::string> &arguments = {},
                 receiver done = {});
  void notify (const std::string &event, const list &arguments = {});

  void stop ();   // close admission and start asynchronous shutdown
  bool poll ();   // scripts or shutdown still in progress
  void finish (); // for callers without a main loop

  // desktop bindings enter Lua only through enqueue. the interpreter may
  // ask the owner to perform a short GTK operation and return a value
  void enqueue (std::function<void (lua_State *)> run);
  value on_owner (std::function<value ()> action);
  void release (command_service::turn cleanup);
  // call the function and arguments on top of from, once, in a later turn. a
  // callback whose owner has gone before it starts is dropped.
  void schedule (lua_State *from, int arguments, std::weak_ptr<void> owner);
  void report (message_kind kind, const std::string &text) const;

  struct core;

private:
  friend struct lua_bindings;
  std::shared_ptr<core> data;
};

void push_value (lua_State *L, const value &v);
value read_value (lua_State *L, int index);

// a C++ function for Lua. exceptions become Lua errors after its locals are
// destroyed, so a binding must not call Lua functions that can raise errors.
using lua_binding = int (*) (lua_State *, lua_runtime &);
void push_binding (lua_State *L, lua_runtime &runtime, lua_binding function,
                   int anchor = 0);
std::string check_text (lua_State *L, int index);
}
