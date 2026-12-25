/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/lua/desktop.hpp"
#include "ui/lua/widget/widgets.hpp"

#include "lua_desktop_prelude.inc"

#include <algorithm>
#include <lua.hpp>

namespace dt::automation
{
// scheduled callbacks name the session as their owner, so its end drops them
struct lua_desktop::session : std::enable_shared_from_this<session>
{
  lua_runtime &runtime;
  lua_desktop_host host;
  std::vector<std::weak_ptr<widget_cell>> widgets{};
  int receiver = LUA_NOREF;

  session (lua_runtime &runtime, lua_desktop_host host)
      : runtime (runtime), host (std::move (host))
  {
  }

  void
  schedule (const value &target, const char *signal)
  {
    auto *L = runtime.state ();
    lua_rawgeti (L, LUA_REGISTRYINDEX, receiver);
    push_value (L, target);
    lua_pushstring (L, signal);
    runtime.schedule (L, 2, weak_from_this ());
  }
};

namespace
{
constexpr char metatable[] = "dt.widget";
constexpr char session_key[] = "dt.desktop";
using held = std::shared_ptr<widget_cell>;

lua_desktop::session &
session_of (lua_State *L)
{
  lua_getfield (L, LUA_REGISTRYINDEX, session_key);
  auto *session = static_cast<lua_desktop::session *> (lua_touserdata (L, -1));
  lua_pop (L, 1);
  if (!session)
    throw std::runtime_error ("the view is closed");
  return *session;
}

widget_cell &
cell (lua_State *L, int index)
{
  auto *owner = static_cast<held *> (luaL_testudata (L, index, metatable));
  if (!owner)
    throw std::invalid_argument ("expected a widget");
  return **owner;
}

std::vector<version_id>
ids (const value &v)
{
  std::vector<version_id> result;
  if (const auto *items = v.as<list> ())
    for (const auto &item : *items)
      if (const auto *id = item.as<std::int64_t> ())
        result.push_back (version_id{ *id });
  return result;
}

int
push_ids (lua_State *L, const auto &versions)
{
  list result;
  for (const auto id : versions)
    result.push_back (id.value);
  push_value (L, result);
  return 1;
}

browse_session &
browse (lua_State *L)
{
  auto *session = session_of (L).host.browse;
  if (!session)
    throw std::runtime_error (
        "the selection is unavailable - no collection is open");
  return *session;
}

int
create (lua_State *L, lua_runtime &)
{
  auto &session = session_of (L);
  const auto name = check_text (L, 1);
  const auto id = std::int64_t (lua_tointeger (L, 2));
  const auto kind
      = std::ranges::find (widget_kinds (), name, [] (const widget_kind &k)
                             { return std::string (k.name); });
  if (kind == widget_kinds ().end ())
    throw std::invalid_argument ("unknown widget " + name);
  auto widget = std::make_shared<widget_cell> (
      *kind,
      [weak = session.weak_from_this (), id] (const char *signal)
        {
          if (const auto session = weak.lock ())
            session->schedule (id, signal);
        });
  std::erase_if (session.widgets, [] (const auto &w) { return w.expired (); });
  session.widgets.push_back (widget);
  new (lua_newuserdatauv (L, sizeof (held), 0)) held (std::move (widget));
  luaL_setmetatable (L, metatable);
  return 1;
}

int
get (lua_State *L, lua_runtime &)
{
  push_value (L, cell (L, 1).get (check_text (L, 2)));
  return 1;
}

int
set (lua_State *L, lua_runtime &)
{
  cell (L, 1).set (check_text (L, 2), read_value (L, 3));
  return 0;
}

int
set_items (lua_State *L, lua_runtime &)
{
  std::vector<std::string> names;
  const auto items = read_value (L, 2);
  for (const auto &item : *items.as<list> ())
    names.push_back (*item.as<std::string> ());
  cell (L, 1).set_items (names);
  return 0;
}

int
insert (lua_State *L, lua_runtime &)
{
  cell (L, 1).insert (cell (L, 2));
  return 0;
}
int
remove (lua_State *L, lua_runtime &)
{
  cell (L, 1).remove (cell (L, 2));
  return 0;
}
int
show (lua_State *L, lua_runtime &)
{
  cell (L, 1).show (cell (L, 2));
  return 0;
}

int
mount (lua_State *L, lua_runtime &)
{
  auto &session = session_of (L);
  if (!session.host.mount)
    throw std::runtime_error (
        "register_lib is unavailable - no view shows script panels");
  lua_panel panel{ check_text (L, 1),
                   check_text (L, 2),
                   bool (lua_toboolean (L, 3)),
                   {},
                   nullptr };
  const auto places = read_value (L, 5);
  for (const auto &item : *places.as<list> ())
    {
      const auto &place = *item.as<record> ();
      const auto *view = place.contains ("view")
                             ? place.at ("view").as<std::string> ()
                             : nullptr;
      const auto *container = place.contains ("container")
                                  ? place.at ("container").as<std::string> ()
                                  : nullptr;
      const auto *position = place.contains ("position")
                                 ? place.at ("position").as<std::int64_t> ()
                                 : nullptr;
      if (!view || !container || !position)
        throw std::invalid_argument (
            "a panel place is {container, position} for a view");
      panel.places.push_back ({ *view, *container, int (*position) });
    }
  auto &widget = cell (L, 6);
  if (!widget.widget)
    throw std::runtime_error ("the view is closed");
  if (gtk_widget_get_parent (widget.widget))
    throw std::invalid_argument ("the widget already has a parent");
  panel.widget = widget.widget;
  if (lua_toboolean (L, 4))
    panel.reset = [weak = session.weak_from_this (),
                   id = std::int64_t (lua_tointeger (L, 7))]
      {
        if (const auto session = weak.lock ())
          session->schedule (id, "reset");
      };
  session.host.mount (panel);
  return 0;
}

int
view (lua_State *L, lua_runtime &)
{
  lua_pushstring (L, session_of (L).host.view.c_str ());
  return 1;
}

int
selection (lua_State *L, lua_runtime &)
{
  return push_ids (L, browse (L).selection ());
}
int
targets (lua_State *L, lua_runtime &)
{
  return push_ids (L, browse (L).freeze ().versions);
}

int
select (lua_State *L, lua_runtime &)
{
  auto &session = browse (L);
  const auto wanted = ids (read_value (L, 1));
  for (const auto id : wanted)
    if (!session.position (id))
      throw std::invalid_argument ("image " + std::to_string (id.value)
                                   + " is not in the collection");
  session.clear_selection ();
  for (const auto id : wanted)
    if (!session.selection ().contains (id))
      session.select ({ session.generation (), id }, selection_mode::toggle);
  if (const auto &changed = session_of (L).host.selection_changed)
    changed ();
  return 0;
}

int
hovered (lua_State *L, lua_runtime &)
{
  const auto id = browse (L).hovering ();
  push_value (L, id ? value (id->value) : value (nullptr));
  return 1;
}
}

lua_desktop::lua_desktop (lua_runtime &runtime, lua_desktop_host host)
    : data (std::make_shared<session> (runtime, std::move (host)))
{
  auto *L = runtime.state ();
  if (luaL_newmetatable (L, metatable))
    {
      lua_pushcfunction (
          L,
          [] (lua_State *T)
            {
              static_cast<held *> (lua_touserdata (T, 1))->~held ();
              return 0;
            });
      lua_setfield (L, -2, "__gc");
    }
  lua_pushlightuserdata (L, data.get ());
  lua_setfield (L, LUA_REGISTRYINDEX, session_key);

  if (luaL_loadbuffer (L, desktop_prelude, sizeof desktop_prelude - 1,
                       "=darktable")
      != LUA_OK)
    throw std::logic_error (lua_tostring (L, -1));
  constexpr std::pair<const char *, lua_binding> bindings[]{
    { "create", create },
    { "get", get },
    { "set", set },
    { "set_items", set_items },
    { "insert", insert },
    { "remove", remove },
    { "show", show },
    { "mount", mount },
    { "view", view },
    { "selection", selection },
    { "targets", targets },
    { "select", select },
    { "hovered", automation::hovered }
  };
  lua_createtable (L, 0, std::size (bindings) + 1);
  for (const auto &[name, function] : bindings)
    {
      push_binding (L, runtime, function);
      lua_setfield (L, -2, name);
    }
  record kinds;
  for (const auto &kind : widget_kinds ())
    {
      record callbacks;
      for (const auto *name : kind.callbacks)
        callbacks.emplace (name, true);
      kinds.emplace (kind.name, std::move (callbacks));
    }
  push_value (L, kinds);
  lua_setfield (L, -2, "kinds");
  if (lua_pcall (L, 1, 1, 0) != LUA_OK)
    throw std::logic_error (lua_tostring (L, -1));
  data->receiver = luaL_ref (L, LUA_REGISTRYINDEX);
}

lua_desktop::~lua_desktop ()
{
  auto *L = data->runtime.state ();
  lua_pushnil (L);
  lua_setfield (L, LUA_REGISTRYINDEX, session_key);
  luaL_unref (L, LUA_REGISTRYINDEX, data->receiver);
  for (const auto &weak : std::exchange (data->widgets, {}))
    if (const auto widget = weak.lock ())
      widget->release ();
}

void
lua_desktop::show_view (const std::string &name)
{
  data->host.view = name;
  data->schedule (name, "view");
}

void
lua_desktop::selection_changed ()
{
  data->runtime.notify ("selection-changed");
}

void
lua_desktop::hovered ()
{
  const auto id
      = data->host.browse ? data->host.browse->hovering () : std::nullopt;
  data->schedule (id ? value (id->value) : value (nullptr), "hover");
}
}
