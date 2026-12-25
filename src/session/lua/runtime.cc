/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/lua/runtime.h"

#include "lua_prelude.inc"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <glib.h>
#include <libintl.h>
#include <list>
#include <lua.hpp>
#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>

extern char **environ;

namespace dt::automation
{
namespace fs = std::filesystem;
using steady = std::chrono::steady_clock;

namespace
{
constexpr int suspended = -1;
constexpr int max_depth = 64;

struct reference
{
  lua_State *L;
  int slot;
  explicit reference (lua_State *L)
      : L (L), slot (luaL_ref (L, LUA_REGISTRYINDEX))
  {
  }
  reference (const reference &) = delete;
  ~reference () { luaL_unref (L, LUA_REGISTRYINDEX, slot); }
  void
  push (lua_State *to) const
  {
    lua_rawgeti (to, LUA_REGISTRYINDEX, slot);
  }
};

struct script
{
  std::unique_ptr<reference> anchor;
  lua_State *thread;
  int arguments;
  lua_runtime::receiver done{};
  std::optional<std::weak_ptr<void>> owner{};
  // pushes results and returns their count once the awaited work is complete
  std::function<std::optional<int> (lua_State *)> wait{};
};

value
read_value (lua_State *L, int index, int depth)
{
  if (depth > max_depth || !lua_checkstack (L, 4))
    throw std::invalid_argument ("a table is nested too deeply");
  index = lua_absindex (L, index);
  switch (lua_type (L, index))
    {
    case LUA_TNONE:
    case LUA_TNIL:
      return nullptr;
    case LUA_TBOOLEAN:
      return bool (lua_toboolean (L, index));
    case LUA_TNUMBER:
      if (lua_isinteger (L, index))
        return std::int64_t (lua_tointeger (L, index));
      return double (lua_tonumber (L, index));
    case LUA_TSTRING:
      {
        std::size_t n;
        const auto *text = lua_tolstring (L, index, &n);
        return std::string (text, n);
      }
    case LUA_TTABLE:
      break;
    default:
      throw std::invalid_argument (std::string ("cannot pass a ")
                                   + luaL_typename (L, index));
    }

  const auto n = lua_rawlen (L, index);
  list items;
  for (std::size_t i = 1; i <= n; ++i)
    {
      lua_rawgeti (L, index, i);
      items.push_back (read_value (L, -1, depth + 1));
      lua_pop (L, 1);
    }
  record fields;
  std::size_t count = 0;
  for (lua_pushnil (L); lua_next (L, index); lua_pop (L, 1))
    {
      ++count;
      if (n)
        continue;
      if (lua_type (L, -2) != LUA_TSTRING)
        throw std::invalid_argument ("table keys must be names or a sequence");
      fields.emplace (lua_tostring (L, -2), read_value (L, -1, depth + 1));
    }
  if (n && count != n)
    throw std::invalid_argument ("a table mixes names with a sequence");
  if (n || !count)
    return items;
  return fields;
}
}

value
read_value (lua_State *L, int index)
{
  return read_value (L, index, 0);
}

void
push_value (lua_State *L, const value &v)
{
  if (!lua_checkstack (L, 4))
    throw std::runtime_error ("value is nested too deeply");
  std::visit (
      [&] (const auto &x)
        {
          using T = std::remove_cvref_t<decltype (x)>;
          if constexpr (std::is_same_v<T, std::nullptr_t>)
            lua_pushnil (L);
          else if constexpr (std::is_same_v<T, bool>)
            lua_pushboolean (L, x);
          else if constexpr (std::is_same_v<T, std::int64_t>)
            lua_pushinteger (L, x);
          else if constexpr (std::is_same_v<T, double>)
            lua_pushnumber (L, x);
          else if constexpr (std::is_same_v<T, std::string>)
            lua_pushlstring (L, x.data (), x.size ());
          else
            {
              lua_createtable (L, 0, 0);
              if constexpr (std::is_same_v<T, list>)
                for (std::size_t i = 0; i < x.size (); ++i)
                  {
                    push_value (L, x[i]);
                    lua_rawseti (L, -2, i + 1);
                  }
              else
                for (const auto &[key, item] : x)
                  {
                    push_value (L, item);
                    lua_setfield (L, -2, key.c_str ());
                  }
            }
        },
      static_cast<const value::base &> (v));
}

std::string
check_text (lua_State *L, int index)
{
  if (lua_type (L, index) != LUA_TSTRING)
    throw std::invalid_argument ("argument " + std::to_string (index)
                                 + " must be text");
  std::size_t n;
  const auto *text = lua_tolstring (L, index, &n);
  return { text, n };
}

static int
_call_binding (lua_State *L)
{
  // Lua unwinds with longjmp, which must not cross a live C++ object
  int count = 0;
  bool failed = false;
  {
    auto &runtime = *static_cast<lua_runtime *> (
        lua_touserdata (L, lua_upvalueindex (1)));
    const auto function = reinterpret_cast<lua_binding> (
        lua_touserdata (L, lua_upvalueindex (2)));
    try
      {
        count = function (L, runtime);
      }
    catch (const std::exception &e)
      {
        lua_pushstring (L, e.what ());
        failed = true;
      }
  }
  if (failed)
    return luaL_error (L, "%s", lua_tostring (L, -1));
  return count == suspended ? lua_yield (L, 0) : count;
}

void
push_binding (lua_State *L, lua_runtime &runtime, lua_binding function)
{
  lua_pushlightuserdata (L, &runtime);
  lua_pushlightuserdata (L, reinterpret_cast<void *> (function));
  lua_pushcclosure (L, _call_binding, 2);
}

struct lua_runtime::core
{
  lua_runtime &self;
  command_service &service;
  lua_options options;
  std::unique_ptr<lua_State, decltype (&lua_close)> L{ luaL_newstate (),
                                                       lua_close };
  std::deque<script> ready;
  std::list<script> waiting;
  script *current = nullptr;
  std::map<std::string, std::shared_ptr<void>, std::less<>> storages;
  std::unique_ptr<reference> dispatch;
  edit_events::subscription listener;
  bool ending = false;

  core (lua_runtime &self, command_service &service, lua_options settings)
      : self (self), service (service), options (std::move (settings))
  {
    if (!L)
      throw std::bad_alloc ();
    if (options.config_dir.empty ())
      options.config_dir = fs::path (g_get_user_config_dir ()) / "darktable";
    if (options.data_dir.empty ())
      options.data_dir = fs::path (g_get_user_data_dir ()) / "darktable";
  }

  fs::path
  preferences () const
  {
    return options.config_dir / "lua.ini";
  }

  script
  create (lua_State *from, int arguments)
  {
    auto *main = L.get ();
    auto *thread = lua_newthread (main);
    script s{ std::make_unique<reference> (main), thread, arguments };
    lua_xmove (from, thread, arguments + 1);
    return s;
  }

  void
  enqueue (script s)
  {
    ready.push_back (std::move (s));
    if (options.wake)
      options.wake ();
  }

  // the top value as text. a failed __tostring must not escape into the host.
  static std::string
  printed (lua_State *T)
  {
    lua_pushcfunction (T,
                       [] (lua_State *L)
                         {
                           luaL_tolstring (L, 1, nullptr);
                           return 1;
                         });
    lua_insert (T, -2);
    if (lua_pcall (T, 1, 1, 0) != LUA_OK)
      return "unprintable value";
    std::size_t n;
    const auto *text = lua_tolstring (T, -1, &n);
    return { text, n };
  }

  void
  conclude (script &s, bool succeeded)
  {
    if (succeeded && lua_gettop (s.thread) == 0)
      lua_pushnil (s.thread);
    const auto text = succeeded && lua_isnil (s.thread, -1)
                          ? std::string{}
                          : printed (s.thread);
    if (!succeeded && !s.done)
      self.report (message_kind::error, text);
    if (s.done)
      s.done (succeeded, text);
  }

  void
  resume (script s)
  {
    // once started, a callback may be halfway through work that needs no view
    if (s.owner && s.owner->expired ())
      return;
    s.owner.reset ();
    auto *before = std::exchange (current, &s);
    int results = 0;
    const int status = lua_resume (s.thread, L.get (), s.arguments, &results);
    current = before;
    if (status == LUA_YIELD)
      {
        // a bare coroutine.yield gives the other scripts a turn
        lua_pop (s.thread, results);
        s.arguments = 0;
        if (s.wait)
          waiting.push_back (std::move (s));
        else
          enqueue (std::move (s));
        return;
      }
    if (status == LUA_OK && results > 1)
      lua_pop (s.thread, results - 1);
    if (status != LUA_OK && lua_type (s.thread, -1) == LUA_TSTRING)
      luaL_traceback (s.thread, s.thread, lua_tostring (s.thread, -1), 0);
    conclude (s, status == LUA_OK);
  }

  // suspend the calling script until ready answers, or block if Lua cannot
  // suspend it
  int
  await (lua_State *T, std::function<std::optional<int> (lua_State *)> answer)
  {
    if (const auto now = answer (T))
      return *now;
    if (current && current->thread == T && lua_isyieldable (T))
      {
        current->wait = std::move (answer);
        return suspended;
      }
    for (;;)
      {
        std::this_thread::sleep_for (std::chrono::milliseconds (1));
        service.poll ();
        if (const auto now = answer (T))
          return *now;
      }
  }

  // for receivers that need an answer in the same turn
  value
  call (const reference &function, const list &arguments)
  {
    auto *main = L.get ();
    auto *thread = lua_newthread (main);
    const reference anchor (main);
    function.push (thread);
    for (const auto &v : arguments)
      push_value (thread, v);
    auto *before = std::exchange (current, nullptr);
    const int status = lua_pcall (thread, arguments.size (), 1, 0);
    current = before;
    if (status == LUA_OK)
      return read_value (thread, -1);
    const auto error = printed (thread);
    self.report (message_kind::error, error);
    throw std::runtime_error (error);
  }
};

void
lua_runtime::report (message_kind kind, const std::string &text) const
{
  if (data->options.message)
    {
      data->options.message (kind, text);
      return;
    }
  const bool plain = kind == message_kind::text || kind == message_kind::toast
                     || kind == message_kind::hint;
  std::fprintf (plain ? stdout : stderr, "%s%s\n",
                kind == message_kind::error ? "lua: " : "", text.c_str ());
}

lua_State *
lua_runtime::state () const
{
  return data->L.get ();
}

void
lua_runtime::schedule (lua_State *from, int arguments,
                       std::weak_ptr<void> owner)
{
  auto s = data->create (from, arguments);
  s.owner = std::move (owner);
  data->enqueue (std::move (s));
}

namespace
{
void
push_reply (lua_State *L, const reply &r)
{
  push_value (L, record{ { "status", outcome_name (r.status) },
                         { "message", r.message } });
  push_value (L, r.body);
  lua_setfield (L, -2, "result");
  if (!r.png.empty ())
    {
      lua_pushlstring (L, reinterpret_cast<const char *> (r.png.data ()),
                       r.png.size ());
      lua_setfield (L, -2, "png");
    }
}

struct key_file
{
  fs::path path;
  std::unique_ptr<GKeyFile, decltype (&g_key_file_free)> owner{
    g_key_file_new (), g_key_file_free
  };
  GKeyFile *file = owner.get ();

  explicit key_file (fs::path source) : path (std::move (source))
  {
    g_autoptr (GError) error = nullptr;
    if (fs::exists (path)
        && !g_key_file_load_from_file (file, path.c_str (), G_KEY_FILE_NONE,
                                       &error))
      throw std::runtime_error (error->message);
  }
  void
  save () const
  {
    fs::create_directories (path.parent_path ());
    g_autoptr (GError) error = nullptr;
    gsize n;
    g_autofree char *text = g_key_file_to_data (file, &n, nullptr);
    if (!g_file_set_contents_full (path.c_str (), text, n,
                                   G_FILE_SET_CONTENTS_CONSISTENT, 0600,
                                   &error))
      throw std::runtime_error (error->message);
  }
};

std::string
escaped (const std::string &name)
{
  if (name.empty ())
    throw std::invalid_argument ("a preference needs a name");
  g_autofree char *text = g_uri_escape_string (name.c_str (), nullptr, false);
  return text;
}

message_kind
kind_of (const std::string &name)
{
  return name == "error"   ? message_kind::error
         : name == "log"   ? message_kind::log
         : name == "toast" ? message_kind::toast
         : name == "hint"  ? message_kind::hint
                           : message_kind::text;
}

std::vector<version_id>
versions (const value &v)
{
  std::vector<version_id> result;
  const auto *items = v.as<list> ();
  if (!items)
    throw std::invalid_argument ("expected a list of images");
  for (const auto &item : *items)
    {
      const auto *fields = item.as<record> ();
      const auto id = fields ? fields->find ("id") : record::const_iterator{};
      const auto *number = fields && id != fields->end ()
                               ? id->second.as<std::int64_t> ()
                               : item.as<std::int64_t> ();
      if (!number)
        throw std::invalid_argument ("expected a list of images");
      result.push_back (version_id{ *number });
    }
  return result;
}
}

// functions of the host table, used only by the prelude
struct lua_bindings
{
  static int
  command (lua_State *L, lua_runtime &runtime)
  {
    auto &core = *runtime.data;
    const auto name = check_text (L, 1);
    const auto given = read_value (L, 2);
    const auto *named = given.as<record> ();
    if (!named && given != value (list{}))
      throw std::invalid_argument ("command arguments are named");
    auto slot = std::make_shared<std::optional<reply>> ();
    core.service.submit (name, named ? *named : record{},
                         [slot] (const reply &r) { *slot = r; });
    return core.await (L,
                       [slot] (lua_State *T) -> std::optional<int>
                         {
                           if (!*slot)
                             return {};
                           push_reply (T, **slot);
                           return 1;
                         });
  }

  static int
  sleep (lua_State *L, lua_runtime &runtime)
  {
    const auto until = steady::now ()
                       + std::chrono::milliseconds (
                           std::max<lua_Integer> (0, lua_tointeger (L, 1)));
    return runtime.data->await (L,
                                [until] (lua_State *)
                                  {
                                    return steady::now () >= until
                                               ? std::optional (0)
                                               : std::nullopt;
                                  });
  }

  static int
  execute (lua_State *L, lua_runtime &runtime)
  {
    auto text = check_text (L, 1);
    char shell[] = "sh", option[] = "-c";
    char *arguments[]{ shell, option, text.data (), nullptr };
    pid_t child;
    if (const int error = posix_spawn (&child, "/bin/sh", nullptr, nullptr,
                                       arguments, environ))
      throw std::system_error (error, std::generic_category ());
    return runtime.data->await (L,
                                [child] (lua_State *T) -> std::optional<int>
                                  {
                                    int status = -1;
                                    if (waitpid (child, &status, WNOHANG) == 0)
                                      return {};
                                    lua_pushinteger (T, status);
                                    return 1;
                                  });
  }

  static int
  read (lua_State *L, lua_runtime &runtime)
  {
    auto *stream
        = static_cast<luaL_Stream *> (luaL_testudata (L, 1, LUA_FILEHANDLE));
    if (!stream || !stream->closef)
      throw std::invalid_argument ("expected an open file");
    return runtime.data->await (
        L,
        [fd = fileno (stream->f)] (lua_State *) -> std::optional<int>
          {
            pollfd entry{ fd, POLLIN, 0 };
            return ::poll (&entry, 1, 0) ? std::optional (0) : std::nullopt;
          });
  }

  static int
  dispatch (lua_State *L, lua_runtime &runtime)
  {
    if (!lua_isfunction (L, 1))
      throw std::invalid_argument ("dispatch needs a function");
    auto &core = *runtime.data;
    core.enqueue (core.create (L, lua_gettop (L) - 1));
    return 0;
  }

  static int
  ending (lua_State *L, lua_runtime &runtime)
  {
    lua_pushboolean (L, runtime.data->ending);
    return 1;
  }

  static int
  message (lua_State *L, lua_runtime &runtime)
  {
    runtime.report (kind_of (check_text (L, 1)), check_text (L, 2));
    return 0;
  }

  static int
  read_preference (lua_State *L, lua_runtime &runtime)
  {
    const key_file store (runtime.data->preferences ());
    g_autofree char *text = g_key_file_get_string (
        store.file, escaped (check_text (L, 1)).c_str (),
        escaped (check_text (L, 2)).c_str (), nullptr);
    lua_pushstring (L, text);
    return 1;
  }

  static int
  write_preference (lua_State *L, lua_runtime &runtime)
  {
    const auto script = escaped (check_text (L, 1)),
               name = escaped (check_text (L, 2));
    key_file store (runtime.data->preferences ());
    const bool found = g_key_file_has_key (store.file, script.c_str (),
                                           name.c_str (), nullptr);
    if (!lua_isnoneornil (L, 3))
      g_key_file_set_string (store.file, script.c_str (), name.c_str (),
                             check_text (L, 3).c_str ());
    else if (found)
      g_key_file_remove_key (store.file, script.c_str (), name.c_str (),
                             nullptr);
    store.save ();
    lua_pushboolean (L, found);
    return 1;
  }

  static int
  preference_names (lua_State *L, lua_runtime &runtime)
  {
    const key_file store (runtime.data->preferences ());
    list names;
    g_auto (GStrv) groups = g_key_file_get_groups (store.file, nullptr);
    for (auto **group = groups; *group; ++group)
      {
        g_auto (GStrv) keys
            = g_key_file_get_keys (store.file, *group, nullptr, nullptr);
        g_autofree char *script = g_uri_unescape_string (*group, nullptr);
        for (auto **key = keys; key && *key; ++key)
          {
            g_autofree char *name = g_uri_unescape_string (*key, nullptr);
            names.push_back ("lua/" + std::string (script) + "/" + name);
          }
      }
    push_value (L, names);
    return 1;
  }

  static int
  translate (lua_State *L, lua_runtime &)
  {
    const auto domain = check_text (L, 1), text = check_text (L, 2);
    const char *name = domain.empty () ? nullptr : domain.c_str ();
    if (lua_isnoneornil (L, 3))
      lua_pushstring (L, dgettext (name, text.c_str ()));
    else
      lua_pushstring (L, dngettext (name, text.c_str (),
                                    check_text (L, 3).c_str (),
                                    lua_tointeger (L, 4)));
    return 1;
  }

  static int
  bind_domain (lua_State *L, lua_runtime &)
  {
    lua_pushstring (L, bindtextdomain (check_text (L, 1).c_str (),
                                       check_text (L, 2).c_str ()));
    return 1;
  }

  // the prelude passes supports, begin, store and finish in this order
  static int
  add_destination (lua_State *L, lua_runtime &runtime)
  {
    auto &core = *runtime.data;
    const auto id = check_text (L, 1);
    struct callbacks
    {
      std::unique_ptr<reference> functions[4];
    };
    auto owned = std::make_shared<callbacks> ();
    for (int i = 0; i < 4; ++i)
      {
        if (!lua_isfunction (L, i + 2))
          continue;
        lua_pushvalue (L, i + 2);
        lua_xmove (L, core.L.get (), 1);
        owned->functions[i] = std::make_unique<reference> (core.L.get ());
      }
    // the export commands outlive neither the runtime nor its registration
    const std::weak_ptr<callbacks> weak = owned;
    const auto call = [weak, &core] (int index, const list &arguments) -> value
      {
        const auto functions = weak.lock ();
        if (!functions)
          throw std::runtime_error ("the script has ended");
        return core.call (*functions->functions[index], arguments);
      };
    destination d{ id };
    if (owned->functions[0])
      d.supports = [=] (export_format f)
        { return call (0, { format_name (f) }) == value (true); };
    if (owned->functions[1])
      d.begin = [=] (const std::string &batch, export_format f,
                     const std::vector<version_id> &images)
        {
          list ids;
          for (const auto image : images)
            ids.push_back (image.value);
          return versions (
              call (1, { batch, format_name (f), std::move (ids) }));
        };
    d.store = [=] (const delivered_file &file)
      {
        const auto answer = call (
            2, { file.batch, file.version.value, file.output.path.string (),
                 format_name (file.output.format), file.index, file.total });
        // only an explicit false certifies that nothing was sent
        return answer == value (false) ? handoff_status::undelivered
                                       : handoff_status::delivered;
      };
    if (owned->functions[3])
      d.end = [=] (const std::string &batch,
                   const std::vector<batch_outcome> &items)
        {
          list files;
          for (const auto &item : items)
            if (item.handoff == handoff_status::delivered && item.file)
              files.push_back (record{ { "image", item.version.value },
                                       { "path", item.path.string () } });
          call (3, { batch, std::move (files) });
        };
    core.service.add_destination (std::move (d));
    core.storages.emplace (id, std::move (owned));
    return 0;
  }

  static int
  remove_destination (lua_State *L, lua_runtime &runtime)
  {
    const auto it = runtime.data->storages.find (check_text (L, 1));
    if (it == runtime.data->storages.end ())
      throw std::invalid_argument ("no such storage");
    runtime.data->service.remove_destination (it->first);
    runtime.data->storages.erase (it);
    return 0;
  }
};

lua_runtime::lua_runtime (command_service &service, edit_events &events,
                          lua_options options)
    : data (std::make_unique<core> (*this, service, std::move (options)))
{
  auto *L = data->L.get ();
  luaL_openlibs (L);
  constexpr std::pair<const char *, lua_binding> bindings[]{
    { "command", lua_bindings::command },
    { "sleep", lua_bindings::sleep },
    { "execute", lua_bindings::execute },
    { "read", lua_bindings::read },
    { "dispatch", lua_bindings::dispatch },
    { "ending", lua_bindings::ending },
    { "message", lua_bindings::message },
    { "read_preference", lua_bindings::read_preference },
    { "write_preference", lua_bindings::write_preference },
    { "preference_names", lua_bindings::preference_names },
    { "translate", lua_bindings::translate },
    { "bind_domain", lua_bindings::bind_domain },
    { "add_destination", lua_bindings::add_destination },
    { "remove_destination", lua_bindings::remove_destination }
  };

  lua_getglobal (L, "package");
  lua_getfield (L, -1, "path");
  std::string path = lua_tostring (L, -1);
  for (const auto &folder :
       { data->options.config_dir / "lua", data->options.data_dir / "lua",
         data->options.data_dir / "lua-scripts" })
    path += ";" + (folder / "?.lua").string ();
  lua_pop (L, 1);
  lua_pushstring (L, path.c_str ());
  lua_setfield (L, -2, "path");
  lua_pop (L, 1);

  if (luaL_loadbuffer (L, prelude, sizeof prelude - 1, "=darktable") != LUA_OK)
    throw std::logic_error (lua_tostring (L, -1));
  lua_createtable (L, 0, std::size (bindings));
  for (const auto &[name, function] : bindings)
    {
      push_binding (L, *this, function);
      lua_setfield (L, -2, name);
    }
  record names;
  for (const auto &spec : commands ())
    names.emplace (spec.name, spec.writes);
  push_value (
      L,
      record{ { "config_dir", data->options.config_dir.string () },
              { "cache_dir",
                (fs::path (g_get_user_cache_dir ()) / "darktable").string () },
              { "data_dir", data->options.data_dir.string () },
              { "share_dir", data->options.data_dir.parent_path ().string () },
              { "tmp_dir", fs::temp_directory_path ().string () },
              { "commands", std::move (names) } });
  lua_setfield (L, -2, "configuration");
  if (lua_pcall (L, 1, 1, 0) != LUA_OK)
    throw std::logic_error (lua_tostring (L, -1));
  // the prelude returns the function that hands an event to its handlers
  data->dispatch = std::make_unique<reference> (L);

  service.observe (
      [this] (const std::string &name, const reply &r)
        {
          const auto *body = r.body.as<record> ();
          if (name != "import_images" || !body)
            return;
          if (const auto images = body->find ("images");
              images != body->end () && !images->second.as<list> ()->empty ())
            notify ("imported", { images->second });
        });
  data->listener = events.subscribe (
      [this] (const edit_event &event)
        {
          if (const auto *saved = std::get_if<saved_edit> (&event))
            notify ("darkroom-image-history-changed",
                    { saved->version.value });
          else if (const auto *change = std::get_if<catalog_change> (&event))
            {
              list ids;
              for (const auto id : change->versions)
                ids.push_back (id.value);
              notify ("collection-changed", { std::move (ids) });
            }
        });
}

lua_runtime::~lua_runtime ()
{
  auto &core = *data;
  core.ending = true;
  core.listener.reset ();
  core.service.observe ({});
  for (const auto &[id, unused] : core.storages)
    core.service.remove_destination (id);
  try
    {
      core.call (*core.dispatch, { "exit" });
    }
  catch (const std::exception &)
    {
    } // already reported
  // suspended scripts end here. their commands still finish in the service.
  const auto abandon = [] (auto &scripts)
    {
      for (auto &s : std::exchange (scripts, {}))
        if (s.done)
          s.done (false, "the application is closing");
    };
  abandon (core.ready);
  abandon (core.waiting);
  core.storages.clear ();
  core.dispatch.reset ();
}

static void
_load (lua_State *L, lua_runtime::core &core, int status,
       const std::vector<std::string> &arguments, lua_runtime::receiver done)
{
  if (status != LUA_OK)
    {
      const std::string error = lua_tostring (L, -1);
      lua_pop (L, 1);
      if (done)
        done (false, error);
      else
        core.self.report (message_kind::error, error);
      return;
    }
  for (const auto &text : arguments)
    lua_pushlstring (L, text.data (), text.size ());
  auto s = core.create (L, arguments.size ());
  s.done = std::move (done);
  core.enqueue (std::move (s));
}

void
lua_runtime::run_string (const std::string &code, receiver done)
{
  auto *L = data->L.get ();
  _load (L, *data,
         luaL_loadbufferx (L, code.data (), code.size (), "=command", "t"), {},
         std::move (done));
}

void
lua_runtime::run_file (const fs::path &file,
                       const std::vector<std::string> &arguments,
                       receiver done)
{
  auto *L = data->L.get ();
  _load (L, *data, luaL_loadfilex (L, file.c_str (), "t"), arguments,
         std::move (done));
}

void
lua_runtime::notify (const std::string &event, const list &arguments)
{
  auto *L = data->L.get ();
  data->dispatch->push (L);
  push_value (L, event);
  for (const auto &v : arguments)
    push_value (L, v);
  data->enqueue (data->create (L, arguments.size () + 1));
}

bool
lua_runtime::poll ()
{
  auto &core = *data;
  if (core.current)
    return true; // a nested main loop must not re-enter the scheduler
  core.service.poll ();
  for (auto it = core.waiting.begin (); it != core.waiting.end ();)
    {
      const auto count = it->wait (it->thread);
      if (!count)
        {
          ++it;
          continue;
        }
      it->arguments = *count;
      it->wait = {};
      core.ready.push_back (std::move (*it));
      it = core.waiting.erase (it);
    }
  // scripts queued by this turn run in the next one
  for (auto n = core.ready.size (); n; --n)
    {
      auto next = std::move (core.ready.front ());
      core.ready.pop_front ();
      core.resume (std::move (next));
    }
  return !core.ready.empty () || !core.waiting.empty ();
}

void
lua_runtime::finish ()
{
  while (poll ())
    if (data->ready.empty ())
      std::this_thread::sleep_for (std::chrono::milliseconds (1));
}
}
