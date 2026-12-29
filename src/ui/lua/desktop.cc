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
namespace
{
constexpr char metatable[] = "dt.widget";
constexpr char receiver[] = "dt.widget.signal";
using view = std::weak_ptr<lua_desktop::session>;
}

struct lua_desktop::session : std::enable_shared_from_this<session>
{
  lua_runtime &runtime;
  lua_desktop_host host;
  std::map<std::int64_t, std::shared_ptr<widget_cell>> widgets;

  session (lua_runtime &runtime, lua_desktop_host host)
      : runtime (runtime), host (std::move (host))
  {
  }

  void
  schedule (const value &target, const char *signal)
  {
    runtime.enqueue (
        [weak = weak_from_this (), target, signal,
         &runtime = runtime] (lua_State *L)
          {
            if (weak.expired ())
              return;
            lua_getfield (L, LUA_REGISTRYINDEX, receiver);
            push_value (L, target);
            lua_pushstring (L, signal);
            runtime.schedule (L, 2, weak);
          });
  }

  browse_session &
  browse () const
  {
    if (!host.browse)
      throw std::runtime_error (
          "the selection is unavailable - no collection is open");
    return *host.browse;
  }

  widget_cell &
  cell (std::int64_t id) const
  {
    return *widgets.at (id);
  }
};

namespace
{
// the interpreter holds only a view identity and the widget number in that
// view. even a finalizer releases the GTK object on its owner
struct handle
{
  lua_runtime &runtime;
  view owner;
  std::int64_t id = 0;
};

void
push_handle (lua_State *L, lua_runtime &runtime, view owner,
             std::int64_t id = 0)
{
  std::construct_at (
      static_cast<handle *> (lua_newuserdatauv (L, sizeof (handle), 0)),
      runtime, std::move (owner), id);
  luaL_setmetatable (L, metatable);
}

const view &
attached (lua_State *L)
{
  return static_cast<handle *> (lua_touserdata (L, lua_upvalueindex (3)))
      ->owner;
}

std::int64_t
widget (lua_State *L, int n)
{
  auto *item = static_cast<handle *> (luaL_testudata (L, n, metatable));
  if (!item || !item->id)
    throw std::invalid_argument ("expected a widget");
  const auto &owner = attached (L);
  if (owner.owner_before (item->owner) || item->owner.owner_before (owner))
    throw std::runtime_error ("the view is closed");
  return item->id;
}

template <typename F>
value
in_view (lua_State *L, lua_runtime &runtime, F action)
{
  return runtime.on_owner (
      [weak = attached (L), action = std::move (action)] () mutable -> value
        {
          auto session = weak.lock ();
          if (!session)
            throw std::runtime_error ("the view is closed");
          if constexpr (std::is_void_v<
                            std::invoke_result_t<F, lua_desktop::session &>>)
            {
              action (*session);
              return {};
            }
          else
            return action (*session);
        });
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

list
numbers (const auto &versions)
{
  list result;
  for (const auto id : versions)
    result.push_back (id.value);
  return result;
}

int
create (lua_State *L, lua_runtime &runtime)
{
  const auto name = check_text (L, 1);
  const auto id = std::int64_t (lua_tointeger (L, 2));
  in_view (L, runtime,
           [id, name] (auto &session)
             {
               const auto kind = std::ranges::find (
                   widget_kinds (), name,
                   [] (const widget_kind &k) { return std::string (k.name); });
               if (kind == widget_kinds ().end ())
                 throw std::invalid_argument ("unknown widget " + name);
               session.widgets.emplace (
                   id, std::make_shared<widget_cell> (
                           *kind,
                           [weak = session.weak_from_this (),
                            id] (const char *signal)
                             {
                               if (const auto session = weak.lock ())
                                 session->schedule (id, signal);
                             }));
             });
  push_handle (L, runtime, attached (L), id);
  return 1;
}

int
get (lua_State *L, lua_runtime &runtime)
{
  push_value (
      L, in_view (L, runtime,
                  [id = widget (L, 1), key = check_text (L, 2)] (auto &session)
                    { return session.cell (id).get (key); }));
  return 1;
}

int
set (lua_State *L, lua_runtime &runtime)
{
  in_view (L, runtime,
           [id = widget (L, 1), key = check_text (L, 2),
            v = read_value (L, 3)] (auto &session)
             { session.cell (id).set (key, v); });
  return 0;
}

int
set_items (lua_State *L, lua_runtime &runtime)
{
  std::vector<std::string> names;
  const auto items = read_value (L, 2);
  for (const auto &item : *items.as<list> ())
    names.push_back (*item.as<std::string> ());
  in_view (L, runtime,
           [id = widget (L, 1), names = std::move (names)] (auto &session)
             { session.cell (id).set_items (names); });
  return 0;
}

template <void (widget_cell::*action) (widget_cell &)>
int
child (lua_State *L, lua_runtime &runtime)
{
  in_view (L, runtime,
           [parent = widget (L, 1), child = widget (L, 2)] (auto &session)
             { (session.cell (parent).*action) (session.cell (child)); });
  return 0;
}

int
mount (lua_State *L, lua_runtime &runtime)
{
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
  in_view (
      L, runtime,
      [panel = std::move (panel), id = widget (L, 6),
       reset = bool (lua_toboolean (L, 4))] (auto &session) mutable
        {
          if (!session.host.mount)
            throw std::runtime_error (
                "register_lib is unavailable - no view shows script panels");
          auto &widget = session.cell (id);
          if (gtk_widget_get_parent (widget.widget))
            throw std::invalid_argument ("the widget already has a parent");
          panel.widget = widget.widget;
          if (reset)
            panel.reset = [weak = session.weak_from_this (), id]
              {
                if (const auto session = weak.lock ())
                  session->schedule (id, "reset");
              };
          session.host.mount (panel);
        });
  return 0;
}

int
selection (lua_State *L, lua_runtime &runtime)
{
  push_value (
      L, in_view (L, runtime, [] (auto &session)
                    { return numbers (session.browse ().selection ()); }));
  return 1;
}

int
targets (lua_State *L, lua_runtime &runtime)
{
  push_value (
      L,
      in_view (L, runtime, [] (auto &session)
                 { return numbers (session.browse ().freeze ().versions); }));
  return 1;
}

int
select (lua_State *L, lua_runtime &runtime)
{
  in_view (L, runtime,
           [wanted = ids (read_value (L, 1))] (auto &view)
             {
               auto &session = view.browse ();
               for (const auto id : wanted)
                 if (!session.position (id))
                   throw std::invalid_argument ("image "
                                                + std::to_string (id.value)
                                                + " is not in the collection");
               session.clear_selection ();
               for (const auto id : wanted)
                 if (!session.selection ().contains (id))
                   session.select ({ session.generation (), id },
                                   selection_mode::toggle);
               if (const auto &changed = view.host.selection_changed)
                 changed ();
             });
  return 0;
}

int
hovered (lua_State *L, lua_runtime &runtime)
{
  push_value (L, in_view (L, runtime,
                          [] (auto &session)
                            {
                              const auto id = session.browse ().hovering ();
                              return id ? value (id->value) : value (nullptr);
                            }));
  return 1;
}

void
install (lua_State *L, lua_runtime &runtime, const view &owner,
         const std::string &initial)
{
  if (luaL_newmetatable (L, metatable))
    {
      lua_pushcfunction (L,
                         [] (lua_State *T) noexcept
                           {
                             auto *item = static_cast<handle *> (
                                 lua_touserdata (T, 1));
                             if (item->id && !item->owner.expired ())
                               item->runtime.release (
                                   [weak = item->owner, id = item->id]
                                     {
                                       if (auto session = weak.lock ())
                                         session->widgets.erase (id);
                                     });
                             std::destroy_at (item);
                             return 0;
                           });
      lua_setfield (L, -2, "__gc");
    }
  lua_pop (L, 1);
  push_handle (L, runtime, owner);
  const auto anchor = lua_gettop (L);
  if (luaL_loadbuffer (L, desktop_prelude, sizeof desktop_prelude - 1,
                       "=darktable")
      != LUA_OK)
    throw std::logic_error (lua_tostring (L, -1));
  constexpr std::pair<const char *, lua_binding> bindings[]{
    { "create", create },
    { "get", get },
    { "set", set },
    { "set_items", set_items },
    { "insert", child<&widget_cell::insert> },
    { "remove", child<&widget_cell::remove> },
    { "show", child<&widget_cell::show> },
    { "mount", mount },
    { "selection", selection },
    { "targets", targets },
    { "select", select },
    { "hovered", hovered }
  };
  lua_createtable (L, 0, std::size (bindings) + 2);
  for (const auto &[name, function] : bindings)
    {
      push_binding (L, runtime, function, anchor);
      lua_setfield (L, -2, name);
    }
  push_value (L, initial);
  lua_setfield (L, -2, "view");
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
  lua_setfield (L, LUA_REGISTRYINDEX, receiver);
  lua_pop (L, 1);
}
}

lua_desktop::lua_desktop (lua_runtime &runtime, lua_desktop_host host)
    : data (std::make_shared<session> (runtime, std::move (host)))
{
  runtime.enqueue (
      [&runtime, weak = view (data), initial = data->host.view] (lua_State *L)
        {
          if (!weak.expired ())
            install (L, runtime, weak, initial);
        });
}

lua_desktop::~lua_desktop ()
{
  for (const auto &[id, widget] : std::exchange (data->widgets, {}))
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
  data->schedule (nullptr, "selection");
}

void
lua_desktop::image_loaded (version_id image)
{
  data->schedule (image.value, "loaded");
}

void
lua_desktop::hovered ()
{
  const auto id
      = data->host.browse ? data->host.browse->hovering () : std::nullopt;
  data->schedule (id ? value (id->value) : value (nullptr), "hover");
}
}
