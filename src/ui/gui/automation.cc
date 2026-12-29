/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/automation.hpp"
#include "ui/gui/view_router.hpp"
#include "ui/views/darkroom.hpp"

#include <algorithm>

namespace dt
{
std::optional<automation::live_document>
script_document (darkroom *room, version_id id, std::function<void ()> wake)
{
  if (!room)
    return {};
  // during navigation neither image may be treated as a closed document
  if (room->switching (id))
    throw automation::rejection (automation::outcome::conflict,
                                 "the active image is changing");
  auto active = room->current ();
  if (!active || active->document.version ().id != id)
    return {};
  return automation::live_document{ active->document, active->actions,
                                    room->saving (),
                                    [room, wake = std::move (wake)]
                                      { return room->observe_save (wake); } };
}

#ifdef DT_LUA
static std::pair<panel_side, panel_slot>
_place (std::string_view name)
{
  // the container names are part of the script API
  using enum panel_slot;
  using enum panel_side;
  struct place
  {
    std::string_view name;
    panel_side side;
    panel_slot slot;
  };
  static constexpr place positions[]{
    { "LEFT_TOP", left, start },
    { "LEFT_CENTER", left, middle },
    { "LEFT_BOTTOM", left, end },
    { "RIGHT_TOP", right, start },
    { "RIGHT_CENTER", right, middle },
    { "RIGHT_BOTTOM", right, end },
    { "TOP_LEFT", header, start },
    { "TOP_CENTER", header, middle },
    { "TOP_RIGHT", header, end },
    { "CENTER_TOP_LEFT", top_toolbar, start },
    { "CENTER_TOP_CENTER", top_toolbar, middle },
    { "CENTER_TOP_RIGHT", top_toolbar, end },
    { "CENTER_BOTTOM_LEFT", bottom_toolbar, start },
    { "CENTER_BOTTOM_CENTER", bottom_toolbar, middle },
    { "CENTER_BOTTOM_RIGHT", bottom_toolbar, end },
    { "BOTTOM", bottom, middle }
  };
  constexpr std::string_view prefix = "DT_UI_CONTAINER_PANEL_";
  if (name.starts_with (prefix))
    {
      const auto found = std::ranges::find (
          positions, name.substr (prefix.size ()), &place::name);
      if (found != std::end (positions))
        return { found->side, found->slot };
    }
  throw std::invalid_argument ("unknown panel container "
                               + std::string (name));
}

void
desktop_automation::mount (const automation::lua_panel &panel)
{
  // a script can put a panel on a different side in each view. the
  // registration owns both strings borrowed by the panel host
  struct entry
  {
    std::string key, label;
    gtk::owned<GtkWidget> widget;
    std::function<void ()> reset;
  };
  std::vector<panel_spec> entries;
  for (const auto &place : panel.places)
    {
      const auto [side, slot] = _place (place.container);
      auto item = std::make_shared<entry> (
          "lua/" + panel.id + "/" + place.view, panel.label,
          gtk::hold (panel.widget), panel.reset);
      entries.push_back ({ .name = item->key.c_str (),
                           .label = item->label.c_str (),
                           .views = { place.view },
                           .side = side,
                           .position = place.position,
                           .build =
                               [item] (desk &)
                             {
                               return panel_instance{ .widget
                                                      = item->widget.get (),
                                                      .reset = item->reset };
                             },
                           .heading = panel.expandable,
                           .resettable = bool (panel.reset),
                           .slot = slot });
    }
  for (auto &entry : entries)
    panels.push_back (owner.panels ().add (std::move (entry)));
}
#endif

desktop_automation::desktop_automation (desk &host, GDBusConnection &bus)
    : owner (host), commands (host.store (), host.events (), host.workers (),
                              { .execution = host.engine (),
                                .collection = &host.browse (),
                                .live =
                                    [this] (version_id id)
                                  {
                                    return script_document (
                                        owner.editor (), id, pump.remote ());
                                  },
                                .wake = pump.remote () })
#ifdef DT_LUA
      ,
      selected (host.browse ().selection ()),
      lua (commands, host.events (),
           { .config_dir = host.settings ().file ().parent_path (),
             .message
             = [this] (automation::message_kind kind, const std::string &text)
               {
                 using kind_t = automation::message_kind;
                 if (!owner.window ())
                   return;
                 if (kind == kind_t::toast || kind == kind_t::hint)
                   owner.toast (text);
                 else
                   owner.report (text, kind == kind_t::error ? severity::error
                                                             : severity::note);
               } })
#endif
{
  dbus_host callbacks{
    .data_dir
    = (std::filesystem::path (g_get_user_data_dir ()) / "darktable").string (),
    .config_dir = host.settings ().file ().parent_path ().string (),
    .quit = [this] { owner.close (); },
    .open = [this] (version_id id) { open (id); }
  };
#ifdef DT_LUA
  view.emplace (lua, automation::lua_desktop_host{ .browse = &host.browse (),
                                                   .view = host.view (),
                                                   .mount
                                                   = [this] (const auto &panel)
                                                     { mount (panel); } });
  callbacks.lua = [this] (const std::string &code, auto reply)
    { lua.run_string (code, std::move (reply)); };
#endif
  remote.emplace (&bus, commands, std::move (callbacks));
#ifdef DT_LUA
  host.browse ().observe_hover ([this] { view->hovered (); });
#endif
}

void
desktop_automation::open (version_id id)
{
  try
    {
      const auto path = version_location (owner.store (), id);
      if (!path)
        return;
      browse_query folder;
      folder.rules.push_back (
          { collection_test{ collection_property::film_roll, comparison::equal,
                             path->parent_path ().string () } });
      owner.filter (std::move (folder));
      owner.open (id);
    }
  catch (const std::exception &error)
    {
      owner.report (error.what (), severity::error);
    }
}

void
desktop_automation::set_engine ()
{
  commands.set_engine (owner.engine ());
}

void
desktop_automation::show_view ()
{
#ifdef DT_LUA
  view->show_view (owner.view ());
#endif
}

void
desktop_automation::update ()
{
#ifdef DT_LUA
  if (selected != owner.browse ().selection ())
    {
      selected = owner.browse ().selection ();
      view->selection_changed ();
    }
  if (auto *room = owner.editor ())
    if (const auto image = room->current ();
        image && loaded != image->document.editor.id ())
      {
        loaded = image->document.editor.id ();
        view->image_loaded (image->document.version ().id);
      }
#endif
}

void
desktop_automation::stop ()
{
  commands.stop ();
#ifdef DT_LUA
  lua.stop ();
  owner.browse ().observe_hover ({});
  view.reset ();
#endif
  remote.reset ();
}

void
desktop_automation::drain (std::function<void ()> done)
{
  settled = std::move (done);
  pump ();
}

void
desktop_automation::poll ()
{
  // during shutdown, resume catalog accounting only after worker writers
  // have released their transactions. the last reply can destroy the desk
  if (!remote && !settled)
    return;
#ifdef DT_LUA
  if (lua.poll ())
    return;
#endif
  if (!commands.poll () && settled)
    std::exchange (settled, {}) ();
}
}
