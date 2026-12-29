/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "session/automation/commands.h"

namespace dt::automation
{
// handlers validate and capture on the owner thread. work only touches what it
// captured, and hands the owner a step to commit or report its result.
struct step;
using finish = std::function<step (context &)>;
struct work
{
  std::function<finish (std::stop_token)> run;
  // a durable action must settle even after cancellation. provide its
  // alternative settlement when the worker never returned one
  finish canceled{};
};
struct pending
{
  std::function<bool ()> ready;
  finish resume;
};
struct step : std::variant<reply, work, pending>
{
  using variant::variant;
};
template <typename T>
pending
await (std::future<T> result, auto resume)
{
  auto ready = std::move (result).share ();
  return { [ready]
             {
               return ready.wait_for (std::chrono::seconds (0))
                      == std::future_status::ready;
             },
           [ready, resume = std::move (resume)] (context &c)
             { return resume (c, ready); } };
}

using handler = step (*) (context &, const record &);

[[noreturn]] void reject (const std::string &message);

// absent and null are the same. any other type is an error, never a default.
template <typename T>
const T *
find (const record &arguments, std::string_view name)
{
  const auto it = arguments.find (name);
  if (it == arguments.end () || it->second.as<std::nullptr_t> ())
    return nullptr;
  const auto *found = it->second.as<T> ();
  if constexpr (std::is_same_v<T, record>)
    {
      // an empty Lua table can be either
      static const record none;
      if (const auto *items = it->second.as<list> (); items && items->empty ())
        return &none;
    }
  if (!found)
    reject ("wrong type for " + std::string (name));
  return found;
}

template <typename T>
T
get (const record &arguments, std::string_view name, T fallback = {})
{
  const auto *found = find<T> (arguments, name);
  return found ? *found : fallback;
}

int get_int (const record &arguments, std::string_view name, int fallback,
             int minimum, int maximum);
std::optional<double> number (const value &v);

version_info target (context &c, const value &v);
void require_revision (const value &v, const version_info &version);
version_info image (context &c, const record &arguments);
struct photo
{
  version_info version;
  edit_session::snapshot root;
  revision_resources resources;
  std::shared_ptr<const output_variables> variables{};
};
photo capture (context &c, const version_info &version,
               original_bindings &originals,
               render_purpose purpose = render_purpose::preview);
value describe (const style_change::refusal &refused);
// one transaction for all heads. any version changed since it was named
// rejects the whole group.
reply save_all (context &c, const std::vector<photo> &photos);
std::vector<version_info> targets (context &c, const record &arguments);
// writes to a version that is open elsewhere in this process would strand its
// session
void require_closed (context &c, std::span<const version_info> versions);

value describe (const settings &params);
record describe (const instance &item);
value operation_schema (std::string_view name);
settings default_settings (std::string_view name);
settings patch (settings params, const record &fields);
void change (edit_session &session, edit_actions &actions, const list &changes,
             const edit_session *live = nullptr);

step import_images (context &, const record &);
step render (context &, const record &);
step image_stats (context &, const record &);
step get_metadata (context &, const record &);
step reset_history (context &, const record &);
step apply_style (context &, const record &);
step export_images (context &, const record &);
}
