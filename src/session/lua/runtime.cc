/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/lua/runtime.h"

#include "lua_prelude.inc"

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <future>
#include <glib.h>
#include <libintl.h>
#include <list>
#include <lua.hpp>
#include <mutex>
#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#include <thread>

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

struct store_permit
{
  std::stop_token revoked, canceled;
};

struct script
{
  std::unique_ptr<reference> anchor;
  lua_State *thread;
  int arguments;
  std::uint64_t receiver = 0;
  std::move_only_function<void (lua_State *, bool)> storage{};
  std::optional<store_permit> before_store{};
  std::optional<std::weak_ptr<void>> owner{};
  // pushes results and returns their count once the awaited work is complete
  std::function<std::optional<int> (lua_State *)> wait{};
  steady::time_point until = steady::time_point::max ();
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
_call_binding (lua_State *L) noexcept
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
    catch (...)
      {
        lua_pushliteral (L, "unexpected script error");
        failed = true;
      }
  }
  if (failed)
    return luaL_error (L, "%s", lua_tostring (L, -1));
  return count == suspended ? lua_yield (L, 0) : count;
}

void
push_binding (lua_State *L, lua_runtime &runtime, lua_binding function,
              int anchor)
{
  lua_pushlightuserdata (L, &runtime);
  lua_pushlightuserdata (L, reinterpret_cast<void *> (function));
  if (anchor)
    lua_pushvalue (L, anchor);
  lua_pushcclosure (L, _call_binding, anchor ? 3 : 2);
}

namespace
{
// a non-yieldable frame can require a nested export, including new scripts
// dispatched by its callbacks. defer unrelated turns until the frame returns
struct deferred_turns
{
  std::list<script> &active;
  std::list<script> held;
  explicit deferred_turns (std::list<script> &turns) : active (turns)
  {
    held.splice (held.end (), active);
  }
  ~deferred_turns () { active.splice (active.begin (), held); }
};

struct inbox
{
  using turn = command_service::turn;
  std::mutex mutex;
  std::condition_variable changed;
  std::deque<turn> incoming, callbacks;
  std::uint64_t state = 0;
  std::atomic<bool> closing = false;

  void
  put (turn next = {}, bool storage = false)
  {
    {
      std::lock_guard lock (mutex);
      if (next)
        (storage ? callbacks : incoming).push_back (std::move (next));
      ++state;
    }
    changed.notify_one ();
  }

  std::uint64_t
  stamp ()
  {
    std::lock_guard lock (mutex);
    return state;
  }

  turn
  take (std::uint64_t before, steady::time_point until, bool nested)
  {
    std::unique_lock lock (mutex);
    changed.wait_until (lock, until,
                        [&]
                          {
                            return state != before || closing
                                   || !callbacks.empty ()
                                   || (!nested && !incoming.empty ());
                          });
    auto &source = callbacks.empty () && !nested ? incoming : callbacks;
    if (source.empty ())
      return {};
    auto next = std::move (source.front ());
    source.pop_front ();
    return next;
  }
};

constexpr auto closing_message = "the application is closing";
using functions = std::array<std::unique_ptr<reference>, 4>;
}

struct lua_runtime::core : std::enable_shared_from_this<core>
{
  lua_runtime &self;
  command_service &service;
  lua_options options;
  const command_service::sender post;
  const std::function<void ()> signal;
  const std::shared_ptr<inbox> queue = std::make_shared<inbox> ();

  // command owner
  edit_events::subscription listener;
  std::map<std::string, std::weak_ptr<const registration>, std::less<>>
      registrations;
  std::map<std::uint64_t, receiver> replies;
  std::uint64_t issued = 0, idle = 0, next_batch = 0;
  bool stopped = false, exited = false;

  // interpreter
  std::unique_ptr<lua_State, decltype (&lua_close)> L{ nullptr, lua_close };
  std::list<script> ready, waiting;
  script *current = nullptr;
  std::map<std::string, functions, std::less<>> storages;
  std::map<std::uint64_t, std::unique_ptr<reference>> extras;
  std::unique_ptr<reference> dispatch;
  std::uint64_t progress = 0, reported = 0;

  std::jthread interpreter;

  core (lua_runtime &self, command_service &service, lua_options settings)
      : self (self), service (service), options (std::move (settings)),
        post (service.remote ()), signal (service.signal ())
  {
    if (options.config_dir.empty ())
      options.config_dir = fs::path (g_get_user_config_dir ()) / "darktable";
    if (options.data_dir.empty ())
      options.data_dir = fs::path (g_get_user_data_dir ()) / "darktable";
  }

  void
  stop ()
  {
    if (std::exchange (stopped, true))
      return;
    queue->closing = true;
    listener.reset ();
    service.observe ({});
    for (const auto &[name, item] : std::exchange (registrations, {}))
      service.remove_storage (item);
    queue->put ();
  }

  void initialize ();
  void turn (std::uint64_t before, steady::time_point until, bool nested);
  void run ();
  storage_batch open (const std::string &id, std::stop_token revoked,
                      std::stop_token canceled, bool supports, bool begin);

  // post at the end of the owner turn. a queued widget signal may still be
  // invalidated by its sender before returning to the main loop
  void
  submit (std::function<void (lua_State *, std::uint64_t)> run,
          receiver done = {})
  {
    if (queue->closing)
      {
        if (done)
          done (false, closing_message);
        return;
      }
    const auto id = ++issued;
    if (done)
      replies.emplace (id, std::move (done));
    post (
        [weak = weak_from_this (), id, run = std::move (run)]
          {
            if (auto owner = weak.lock (); owner && !owner->queue->closing)
              owner->queue->put (
                  [vm = owner.get (), id, run]
                    {
                      vm->progress = id;
                      run (vm->L.get (), id);
                    });
          });
  }

  void
  reply_to (std::uint64_t id, bool ok, std::string message)
  {
    post (
        [weak = weak_from_this (), id, ok, message = std::move (message)]
          {
            auto owner = weak.lock ();
            if (!owner)
              return;
            if (auto answer = owner->replies.extract (id); answer)
              answer.mapped () (ok, message);
            else if (!ok)
              owner->report (message_kind::error, message);
          });
  }

  void report (message_kind kind, const std::string &text) const;

  // only the interpreter waits for short owner transactions. commands use
  // await instead because they can require further interpreter work
  template <typename F>
  auto
  on_owner (F action)
  {
    if (queue->closing)
      throw job_canceled{};
    std::packaged_task<std::invoke_result_t<F> ()> job (std::move (action));
    auto result = job.get_future ();
    post (
        [queue = queue, job = std::move (job)] () mutable
          {
            if (!queue->closing)
              job ();
            queue->put ();
          });
    std::unique_lock lock (queue->mutex);
    queue->changed.wait (lock,
                         [&]
                           {
                             return queue->closing
                                    || result.wait_for (
                                           std::chrono::seconds (0))
                                           == std::future_status::ready;
                           });
    if (queue->closing)
      throw job_canceled{};
    lock.unlock ();
    return result.get ();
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
    if (s.storage)
      return s.storage (s.before_store ? nullptr : s.thread, succeeded);
    if (!s.receiver && succeeded)
      return;
    auto text = succeeded && lua_isnil (s.thread, -1) ? std::string{}
                                                      : printed (s.thread);
    if (s.receiver)
      reply_to (s.receiver, succeeded, std::move (text));
    else
      self.report (message_kind::error, text);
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
    const int status = lua_resume (
        s.thread, before ? before->thread : L.get (), s.arguments, &results);
    current = before;
    if (status == LUA_YIELD)
      {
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

  int
  await (lua_State *T, std::function<std::optional<int> (lua_State *)> answer,
         steady::time_point until = steady::time_point::max ())
  {
    auto before = queue->stamp ();
    if (auto count = answer (T))
      return *count;
    if (current && current->thread == T && lua_isyieldable (T))
      {
        current->wait = std::move (answer);
        current->until = until;
        return suspended;
      }
    deferred_turns queued (ready), sleepers (waiting);
    while (!queue->closing)
      {
        turn (before, until, true);
        before = queue->stamp ();
        if (auto count = answer (T))
          return *count;
        if (until <= steady::now ())
          until = steady::now () + std::chrono::milliseconds (5);
      }
    throw job_canceled{};
  }

  script
  storage_call (const reference &function, const list &arguments,
                std::uint64_t batch, bool last)
  {
    auto *main = L.get ();
    auto *thread = lua_newthread (main);
    script next{ std::make_unique<reference> (main), thread,
                 int (arguments.size ()) + bool (batch) };
    function.push (thread);
    for (const auto &v : arguments)
      push_value (thread, v);
    if (batch)
      {
        auto &extra = extras[batch];
        if (!extra)
          {
            lua_newtable (main);
            extra = std::make_unique<reference> (main);
          }
        extra->push (thread);
        if (last)
          extras.erase (batch);
      }
    return next;
  }
};

void
lua_runtime::core::report (message_kind kind, const std::string &text) const
{
  if (options.message)
    {
      options.message (kind, text);
      return;
    }
  const bool plain = kind == message_kind::text || kind == message_kind::toast
                     || kind == message_kind::hint;
  std::fprintf (plain ? stdout : stderr, "%s%s\n",
                kind == message_kind::error ? "lua: " : "", text.c_str ());
}

void
lua_runtime::report (message_kind kind, const std::string &text) const
{
  data->post (
      [weak = data->weak_from_this (), kind, text]
        {
          if (auto owner = weak.lock ())
            owner->report (kind, text);
        });
}

void
lua_runtime::enqueue (std::function<void (lua_State *)> run)
{
  data->submit ([run = std::move (run)] (lua_State *L, std::uint64_t)
                  { run (L); });
}

value
lua_runtime::on_owner (std::function<value ()> action)
{
  return data->on_owner (std::move (action));
}

void
lua_runtime::release (command_service::turn cleanup)
{
  data->post (std::move (cleanup));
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
    if (core.queue->closing)
      {
        push_reply (L, { outcome::canceled, {}, closing_message });
        return 1;
      }
    auto slot = std::make_shared<std::promise<reply>> ();
    auto result = slot->get_future ().share ();
    core.post (
        [service = &core.service, queue = core.queue, slot, name,
         arguments = named ? *named : record{}] () mutable
          {
            if (!queue->closing)
              service->submit (name, std::move (arguments),
                               [slot, queue] (const reply &r)
                                 {
                                   slot->set_value (r);
                                   queue->put ();
                                 });
          });
    return core.await (L,
                       [result] (lua_State *T) -> std::optional<int>
                         {
                           if (result.wait_for (std::chrono::seconds (0))
                               != std::future_status::ready)
                             return {};
                           push_reply (T, result.get ());
                           return 1;
                         });
  }

  static int
  sleep (lua_State *L, lua_runtime &runtime)
  {
    if (runtime.data->queue->closing)
      throw job_canceled{};
    const auto until = steady::now ()
                       + std::chrono::milliseconds (
                           std::max<lua_Integer> (0, lua_tointeger (L, 1)));
    return runtime.data->await (
        L,
        [until] (lua_State *)
          {
            return steady::now () >= until ? std::optional (0) : std::nullopt;
          },
        until);
  }

  static int
  execute (lua_State *L, lua_runtime &runtime)
  {
    if (runtime.data->queue->closing)
      throw job_canceled{};
    auto text = check_text (L, 1);
    char shell[] = "sh", option[] = "-c";
    char *arguments[]{ shell, option, text.data (), nullptr };
    pid_t child;
    if (const int error = posix_spawn (&child, "/bin/sh", nullptr, nullptr,
                                       arguments, environ))
      throw std::system_error (error, std::generic_category ());
    return runtime.data->await (
        L,
        [child] (lua_State *T) -> std::optional<int>
          {
            int status = -1;
            if (waitpid (child, &status, WNOHANG) == 0)
              return {};
            lua_pushinteger (T, status);
            return 1;
          },
        steady::now () + std::chrono::milliseconds (5));
  }

  static int
  read (lua_State *L, lua_runtime &runtime)
  {
    if (runtime.data->queue->closing)
      throw job_canceled{};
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
          },
        steady::now () + std::chrono::milliseconds (5));
  }

  static int
  dispatch (lua_State *L, lua_runtime &runtime)
  {
    if (runtime.data->queue->closing)
      throw job_canceled{};
    if (!lua_isfunction (L, 1))
      throw std::invalid_argument ("dispatch needs a function");
    auto &core = *runtime.data;
    core.enqueue (core.create (L, lua_gettop (L) - 1));
    return 0;
  }

  static int
  ending (lua_State *L, lua_runtime &runtime)
  {
    lua_pushboolean (L, runtime.data->queue->closing.load ());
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

  static int
  enter_store (lua_State *L, lua_runtime &runtime)
  {
    auto &core = *runtime.data;
    auto &permit = core.current->before_store;
    const bool enter = !core.queue->closing
                       && !permit->revoked.stop_requested ()
                       && !permit->canceled.stop_requested ();
    if (enter)
      permit.reset ();
    lua_pushboolean (L, enter);
    return 1;
  }

  static int
  add_destination (lua_State *L, lua_runtime &runtime)
  {
    auto &core = *runtime.data;
    const auto id = check_text (L, 1);
    if (core.storages.contains (id))
      throw std::invalid_argument ("destination already registered");
    functions callbacks;
    for (std::size_t i = 0; i < callbacks.size (); ++i)
      if (lua_isfunction (L, i + 2))
        {
          lua_pushvalue (L, i + 2);
          lua_xmove (L, core.L.get (), 1);
          callbacks[i] = std::make_unique<reference> (core.L.get ());
        }
    const bool supports = bool (callbacks[0]), begin = bool (callbacks[1]);
    core.storages.emplace (id, std::move (callbacks));
    try
      {
        core.on_owner (
            [&core, id, supports, begin]
              {
                auto target = core.service.add_storage (
                    id,
                    [&core, id, supports, begin] (std::stop_token revoked,
                                                  std::stop_token canceled)
                      {
                        return core.open (id, revoked, canceled, supports,
                                          begin);
                      });
                core.registrations.emplace (id, target);
              });
      }
    catch (...)
      {
        core.storages.erase (id);
        throw;
      }
    return 0;
  }

  static int
  remove_destination (lua_State *L, lua_runtime &runtime)
  {
    auto &core = *runtime.data;
    const auto id = check_text (L, 1);
    const auto it = core.storages.find (id);
    if (it == core.storages.end ())
      throw std::invalid_argument ("no such storage");
    core.on_owner (
        [&core, id]
          {
            core.service.remove_storage (
                core.registrations.extract (id).mapped ());
          });
    core.storages.erase (it);
    return 0;
  }
};

namespace
{
enum class phase
{
  supports,
  begin,
  store,
  end
};

// a failed finalizer cannot release a table keyed by a reusable batch name
// the table belongs to this invocation alone
struct invocation
{
  lua_runtime::core &owner;
  const std::string id;
  const std::stop_token revoked, canceled;
  const std::uint64_t key;

  const std::shared_ptr<inbox> queue = owner.queue;

  ~invocation ()
  {
    if (!queue->closing)
      queue->put ([key = key, vm = &owner] { vm->extras.erase (key); }, true);
  }

  template <typename T, typename Read>
  std::future<T>
  submit (phase stage, list args, Read read) const
  {
    std::packaged_task<T (lua_State *, bool)> task (
        [vm = &owner, read] (lua_State *L, bool ok)
          {
            if (!L)
              {
                // the only point where we can certify a queued send never
                // started
                if constexpr (std::is_same_v<T, handoff_status>)
                  return handoff_status::undelivered;
                throw job_canceled{};
              }
            if (!ok)
              {
                auto error = vm->printed (L);
                vm->self.report (message_kind::error, error);
                throw std::runtime_error (error);
              }
            return read (automation::read_value (L, -1));
          });
    auto answer = task.get_future ();
    auto complete = [task = std::move (task), signal = owner.signal] (
                        lua_State *L, bool success) mutable
      {
        task (L, success);
        signal ();
      };
    queue->put (
        [this, stage, args = std::move (args),
         complete = std::move (complete)] () mutable
          {
            if (queue->closing || revoked.stop_requested ()
                || (stage != phase::end && canceled.stop_requested ()))
              return complete (nullptr, false);
            const auto &function = owner.storages.at (id)[std::size_t (stage)];
            auto next = owner.storage_call (*function, args,
                                            stage == phase::supports ? 0 : key,
                                            stage == phase::end);
            if (stage == phase::store)
              next.before_store = store_permit{ revoked, canceled };
            next.storage = std::move (complete);
            owner.resume (std::move (next));
          },
        true);
    return answer;
  }
};
}

storage_batch
lua_runtime::core::open (const std::string &id, std::stop_token revoked,
                         std::stop_token canceled, bool supports, bool begin)
{
  const auto target = std::make_shared<invocation> (*this, id, revoked,
                                                    canceled, ++next_batch);
  storage_batch receiver;
  if (supports)
    receiver.supports = [target] (export_format format)
      {
        return target->submit<bool> (phase::supports, { format_name (format) },
                                     [] (const value &v)
                                       { return v == value (true); });
      };
  if (begin)
    receiver.begin =
        [target] (export_format format, const std::vector<version_id> &images)
      {
        list ids;
        for (const auto image : images)
          ids.push_back (image.value);
        return target->submit<std::vector<version_id>> (
            phase::begin, { format_name (format), std::move (ids) }, versions);
      };
  receiver.store = [target] (const delivered_file &file)
    {
      return target->submit<handoff_status> (
          phase::store,
          { file.version.value, file.output.path.string (),
            format_name (file.output.format), file.index, file.total },
          [] (const value &v)
            {
              // only an explicit false certifies that nothing was sent
              return v == value (false) ? handoff_status::undelivered
                                        : handoff_status::delivered;
            });
    };
  receiver.end = [target] (const std::vector<batch_outcome> &items)
    {
      list files;
      for (const auto &item : items)
        if (item.handoff == handoff_status::delivered && item.file)
          files.push_back (record{ { "image", item.version.value },
                                   { "path", item.path.string () } });
      return target->submit<void> (phase::end, { std::move (files) },
                                   [] (const value &) {});
    };
  return receiver;
}

void
lua_runtime::core::initialize ()
{
  this->L.reset (luaL_newstate ());
  auto *L = this->L.get ();
  if (!L)
    throw std::bad_alloc ();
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
    { "enter_store", lua_bindings::enter_store },
    { "remove_destination", lua_bindings::remove_destination }
  };

  lua_getglobal (L, "package");
  lua_getfield (L, -1, "path");
  std::string path = lua_tostring (L, -1);
  for (const auto &folder :
       { options.config_dir / "lua", options.data_dir / "lua",
         options.data_dir / "lua-scripts" })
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
      push_binding (L, self, function);
      lua_setfield (L, -2, name);
    }
  record names;
  for (const auto &spec : commands ())
    names.emplace (spec.name, spec.writes);
  push_value (
      L,
      record{ { "config_dir", options.config_dir.string () },
              { "cache_dir",
                (fs::path (g_get_user_cache_dir ()) / "darktable").string () },
              { "data_dir", options.data_dir.string () },
              { "share_dir", options.data_dir.parent_path ().string () },
              { "tmp_dir", fs::temp_directory_path ().string () },
              { "commands", std::move (names) } });
  lua_setfield (L, -2, "configuration");
  if (lua_pcall (L, 1, 1, 0) != LUA_OK)
    throw std::logic_error (lua_tostring (L, -1));
  // the prelude returns the function that hands an event to its handlers
  dispatch = std::make_unique<reference> (L);

  // newly created Lua threads inherit the main state's hook and extra space
  *static_cast<std::atomic<bool> **> (lua_getextraspace (L)) = &queue->closing;
  lua_sethook (
      L,
      [] (lua_State *T, lua_Debug *) noexcept
        {
          if (**static_cast<std::atomic<bool> **> (lua_getextraspace (T)))
            luaL_error (T, "the application is closing");
        },
      LUA_MASKCOUNT, 10000);
}

void
lua_runtime::core::turn (std::uint64_t before, steady::time_point until,
                         bool nested)
{
  for (auto it = waiting.begin (); it != waiting.end ();)
    {
      const auto count = it->wait (it->thread);
      if (!count)
        {
          // only descriptor and child process waits need another probe
          if (it->until <= steady::now ())
            it->until = steady::now () + std::chrono::milliseconds (5);
          until = std::min (until, it->until);
          ++it;
          continue;
        }
      it->arguments = *count;
      it->wait = {};
      ready.splice (ready.begin (), waiting, it++);
    }
  if (!nested && ready.empty () && waiting.empty () && reported != progress)
    {
      reported = progress;
      post (
          [weak = weak_from_this (), sequence = reported]
            {
              if (auto owner = weak.lock ())
                owner->idle = sequence;
            });
    }
  if (!ready.empty ())
    {
      auto next = std::move (ready.front ());
      ready.pop_front ();
      resume (std::move (next));
      until = steady::now ();
    }
  if (auto next = queue->take (before, until, nested))
    try
      {
        next ();
      }
    catch (const std::exception &e)
      {
        self.report (message_kind::error, e.what ());
      }
}

void
lua_runtime::core::run ()
{
  try
    {
      initialize ();
      while (!queue->closing)
        turn (queue->stamp (), steady::time_point::max (), false);
    }
  catch (const std::exception &error)
    {
      queue->closing = true;
      self.report (message_kind::error, error.what ());
    }
  while (auto next = queue->take (0, steady::now (), true))
    next ();
  if (dispatch)
    {
      lua_sethook (L.get (), nullptr, 0, 0);
      dispatch->push (L.get ());
      lua_pushliteral (L.get (), "exit");
      if (lua_pcall (L.get (), 1, 0, 0) != LUA_OK)
        self.report (message_kind::error, printed (L.get ()));
    }
  // an intermediate-export listener may have suspended before store
  for (auto *scripts : { &ready, &waiting })
    {
      for (auto &s : *scripts)
        if (s.before_store)
          s.storage (nullptr, false);
      scripts->clear ();
    }
  storages.clear ();
  extras.clear ();
  dispatch.reset ();
  L.reset ();
  post (
      [weak = weak_from_this ()]
        {
          if (auto owner = weak.lock ())
            {
              owner->stop ();
              owner->exited = true;
              for (auto &[id, answer] : std::exchange (owner->replies, {}))
                answer (false, closing_message);
            }
        });
}

lua_runtime::lua_runtime (command_service &service, edit_events &events,
                          lua_options options)
    : data (std::make_shared<core> (*this, service, std::move (options)))
{
  data->interpreter = std::jthread ([vm = data.get ()] { vm->run (); });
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
  stop ();
  finish ();
}

void
lua_runtime::stop ()
{
  data->stop ();
}

static void
_load (lua_State *L, lua_runtime::core &core, int status,
       const std::vector<std::string> &arguments, std::uint64_t id)
{
  if (status != LUA_OK)
    {
      const std::string error = lua_tostring (L, -1);
      lua_pop (L, 1);
      core.reply_to (id, false, error);
      return;
    }
  for (const auto &text : arguments)
    lua_pushlstring (L, text.data (), text.size ());
  auto s = core.create (L, arguments.size ());
  s.receiver = id;
  core.enqueue (std::move (s));
}

void
lua_runtime::run_string (const std::string &code, receiver done)
{
  data->submit (
      [this, code] (lua_State *L, auto id)
        {
          _load (L, *data,
                 luaL_loadbufferx (L, code.data (), code.size (), "=command",
                                   "t"),
                 {}, id);
        },
      std::move (done));
}

void
lua_runtime::run_file (const fs::path &file,
                       const std::vector<std::string> &arguments,
                       receiver done)
{
  data->submit (
      [this, file, arguments] (lua_State *L, auto id)
        {
          _load (L, *data, luaL_loadfilex (L, file.c_str (), "t"), arguments,
                 id);
        },
      std::move (done));
}

void
lua_runtime::notify (const std::string &event, const list &arguments)
{
  enqueue (
      [this, event, arguments] (lua_State *L)
        {
          data->dispatch->push (L);
          push_value (L, event);
          for (const auto &v : arguments)
            push_value (L, v);
          data->enqueue (data->create (L, arguments.size () + 1));
        });
}

bool
lua_runtime::poll ()
{
  const auto owner = data;
  owner->service.poll ();
  return owner->queue->closing ? !owner->exited : owner->idle != owner->issued;
}

void
lua_runtime::finish ()
{
  const auto owner = data;
  owner->service.run_until (
      [&]
        {
          return owner->queue->closing ? owner->exited
                                       : owner->idle == owner->issued;
        });
}
}
