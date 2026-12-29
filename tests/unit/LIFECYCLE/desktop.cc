/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/catalog_handoff.h"
#include "ops/exposure/settings.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/profile.h"

#include <algorithm>
#include <semaphore>

using namespace dt;
using namespace dt::cases;
using namespace std::chrono_literals;

namespace
{
struct answer
{
  std::string text, error;
  bool ready = false;
};

// tests/unit/GTK_BUILD/run.sh supplies a fresh bus as well as an X server
struct client
{
  GDBusConnection *bus;

  std::shared_ptr<answer>
  send (const char *name, const char *argument = nullptr)
  {
    auto response = std::make_shared<answer> ();
    gtk::async (
        [response] (GDBusConnection *source, GAsyncResult *result)
          {
            g_autoptr (GError) error = nullptr;
            g_autoptr (GVariant) reply
                = g_dbus_connection_call_finish (source, result, &error);
            check (!response->ready);
            if (error)
              response->error = error->message;
            else if (g_variant_is_of_type (reply, G_VARIANT_TYPE ("(s)")))
              {
                const char *value;
                g_variant_get (reply, "(&s)", &value);
                response->text = value;
              }
            else if (g_variant_is_of_type (reply, G_VARIANT_TYPE ("(i)")))
              {
                gint32 value;
                g_variant_get (reply, "(i)", &value);
                response->text = std::to_string (value);
              }
            response->ready = true;
          },
        g_dbus_connection_call, bus, "org.darktable.service", "/darktable",
        "org.darktable.service.Remote", name,
        argument ? g_variant_new ("(s)", argument) : nullptr, nullptr,
        G_DBUS_CALL_FLAGS_NO_AUTO_START, 5000, nullptr);
    return response;
  }

  std::string
  call (const char *name, const char *argument = nullptr)
  {
    const auto response = send (name, argument);
    wait ([&] { return response->ready; });
    if (!response->error.empty ())
      g_error ("%s: %s", name, response->error.c_str ());
    return response->text;
  }

  bool
  connected ()
  {
    g_autoptr (GVariant) name = g_dbus_connection_call_sync (
        bus, "org.freedesktop.DBus", "/org/freedesktop/DBus",
        "org.freedesktop.DBus", "NameHasOwner",
        g_variant_new ("(s)", "org.darktable.service"), G_VARIANT_TYPE ("(b)"),
        G_DBUS_CALL_FLAGS_NONE, 1000, nullptr, nullptr);
    check (name);
    gboolean owned;
    g_variant_get (name, "(b)", &owned);
    return owned;
  }
};

#ifdef DT_LUA
void
_register (client &peer)
{
  check (peer.call ("Lua", R"(
    dt = require "darktable"
    assert(dt.configuration.has_gui)
    views, selected, hover, loaded, clicks = "", 0, "", 0, 0
    dt.register_event("views", "view-changed", function(_,a,b)
      views = views .. a.id .. "/" .. b.id
    end)
    dt.register_event("selection", "selection-changed", function()
      selected = selected + 1
    end)
    dt.register_event("hover", "mouse-over-image-changed", function(_,photo)
      hover = hover .. (photo and photo.id or "-")
    end)
    dt.register_event("load", "darkroom-image-loaded", function(_,ok,photo)
      assert(ok and photo.id == 1)
      loaded = loaded + 1
    end)
    button = dt.new_widget("button") {
      label = "script exposure",
      clicked_callback = function() clicks = clicks + 1 end
    }
    dt.register_lib("probe", "script panel", true, true,
        { [dt.gui.views.lighttable] = {"DT_UI_CONTAINER_PANEL_RIGHT_CENTER", 25},
          [dt.gui.views.darkroom] = {"DT_UI_CONTAINER_PANEL_LEFT_CENTER", 15} },
        button)
    return dt.gui.current_view().id
  )") == "lighttable");
}

void
_desktop (desk &host, client &peer, const profile &paths)
{
  check (peer.call ("Lua", "return dt.configuration.config_dir")
         == paths.config.string ());
  check (peer.call ("Lua", "return views .. loaded")
         == "lighttable/darkroom1");
  auto *button = host.panels ().widget ("lua/probe/darkroom");
  check (GTK_IS_BUTTON (button)
         && !host.panels ().widget ("lua/probe/lighttable"));
  g_signal_emit_by_name (button, "clicked");
  check (peer.call ("Lua", "return clicks") == "1");
  auto &browse = host.browse ();
  const auto cell = browse.page (0, 1).cell (0);
  check (browse.hover (cell) && browse.hover (cell));
  check (browse.hover ({}) && browse.hover ({}));
  check (peer.call ("Lua", "return hover") == "1-");
  check (peer.call (
             "Lua",
             "dt.gui.selection({dt.database[1]}) return #dt.gui.selection()")
         == "1");
  wait ([&] { return !host.busy (); });
  check (peer.call ("Lua", "return selected") == "1");

  auto active = host.editor ()->current ();
  const auto before = active->document.editor.revisions ().size ();
  check (peer.call ("Lua", R"(
    local r = dt.command("change_edit", {
        image=1, changes={{operation="exposure", fields={ev=1.5}}}
    })
    return r.changed
  )") == "true");
  check (!active->document.unsaved ()
         && active->document.editor.revisions ().size () == before + 1);
  auto saved = read_document (host.store (), version_id{ 1 });
  check (saved.root->stack.back ().params.as<exposure_settings> ().ev == 1.5f);
  check (host.run ("undo") && active->document.unsaved ());
  check (host.show ("lighttable"));
  wait ([&] { return !host.busy () && !host.editor (); });
  check (host.panels ().widget ("lua/probe/lighttable") == button);
  check (peer.call ("Lua", "return dt.gui.current_view().id") == "lighttable");
}

std::shared_ptr<answer>
_handoff (desk &host, client &peer)
{
  auto held = peer.send ("Lua", R"(
    dt.register_storage("held", "held", function()
      dt.print_log("entered storage")
      dt.control.sleep(60000)
    end)
    return dt.request("export_images",
      { destination="held", key="local", images={1}, format="png" }).status
  )");
  wait (
      [&]
        {
          return std::ranges::find (host.messages ().history (),
                                    "entered storage", &message::text)
                 != host.messages ().history ().end ();
        });
  check (!held->ready);
  return held;
}
#endif

void
_run (GtkApplication *app, const profile &paths)
{
  settings_store settings (paths.config / "prefs.ini");
  settings.override ("ui/welcomed=1");
  settings.override ("backup/days=0");
  client peer{ g_application_get_dbus_connection (G_APPLICATION (app)) };
  check (peer.bus && !peer.connected ());
  const auto start = [&] (const std::filesystem::path &catalog)
    {
      auto host = std::make_unique<desk> (
          app, desk::options{ .catalog = catalog,
                              .settings = settings,
                              .parts = desktop_parts (),
                              .bus = peer.bus });
      wait ([&] { return peer.connected () && !host->busy (); });
      return host;
    };
  auto host = start (paths.database);
#ifdef DT_LUA
  _register (peer);
#else
  const auto missing = peer.send ("Lua", "return true");
  wait ([&] { return missing->ready; });
  check (missing->error.contains ("UnknownMethod"));
#endif
  const auto path = paths.home / "chart.tif";
  write_chart (path);
#ifdef DT_LUA
  const auto engine = std::make_shared<render_dispatch> ();
  host->set_engine (engine);
  const auto stats = "return dt.command('image_stats',{photo=[["
                     + path.string () + "]]}).width";
  check (peer.call ("Lua", stats.c_str ()) == "5" && engine->peak ());
#endif
  check (peer.call ("Open", path.string ().c_str ()) == "1");
  wait (
      [&]
        {
          return host->editor () && host->editor ()->current ()
                 && !host->busy ();
        });
#ifdef DT_LUA
  _desktop (*host, peer, paths);
  check (host->open (version_id{ 1 }));
  wait ([&] { return host->editor ()->current () && !host->busy (); });
  auto held = _handoff (*host, peer);
#endif
  std::binary_semaphore entered{ 0 }, release{ 0 };
  bool late = false, heartbeat = false;
  gtk::wakeup ready (
      [&]
        {
          heartbeat = true;
          release.release ();
        });
  host->jobs ().start (
      "held",
      [&] (std::stop_token stop, job_progress &)
        {
          std::stop_callback resume (stop, ready.remote ());
          entered.release ();
          check (release.try_acquire_for (5s));
          check (stop.stop_requested ());
          return 1;
        },
      [&] (auto, bool)
        {
          late = true;
          return job_report{};
        });
  check (entered.try_acquire_for (5s));
  {
    const auto image = host->editor ()->current ();
    check (image->actions.send (
               image->document.editor.id (),
               add_instance{ { instance_id{ 7 }, exposure_settings{ 2.5f } } })
           == action_result::changed);
    check (host->editor ()->save () && host->editor ()->saving ());
  }
  unsigned left = 0;
  host->leave (
      [&]
        {
          check (heartbeat && !late && !host->busy ());
          host.reset ();
          ++left;
        });
  wait ([&] { return !host && !peer.connected (); });
  check (left == 1);
  auto reopened = catalog_store::read_only (paths.database);
  const auto doc = read_document (reopened, version_id{ 1 });
  check (doc.root->stack.back ().id == instance_id{ 7 }
         && doc.root->stack.back ().params.as<exposure_settings> ().ev
                == 2.5f);
#ifdef DT_LUA
  wait ([&] { return held->ready; });
  check (held->error.contains ("closing"));
  const auto receipts = unresolved_handoffs (reopened);
  check (receipts.size () == 1
         && receipts.front ().status == handoff_status::unknown);
#endif
  host = start (paths.home / "second.db");
#ifdef DT_LUA
  check (peer.call ("Lua", "return tostring(dt) .. #darktable.database")
         == "nil0");
#endif
  peer.call ("Quit");
  wait (
      [&]
        { return !host->window () && !host->busy () && !peer.connected (); });
  check (left == 1 && !late);
}
}

int
main ()
{
  profile paths;
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.lifecycle", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  _run (app, paths);
}
