/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/automation/dbus.hpp"
#include "fixture.h"
#include "session/automation/pump.h"
#ifdef DT_LUA
#include "session/lua/runtime.h"
#endif

#include <functional>
#include <gio/gio.h>
#include <utility>

using namespace dt;
using namespace dt::cases;
using automation::command_service;

using connection
    = std::unique_ptr<GDBusConnection, decltype (&g_object_unref)>;

// both ends live on a bus started for this test, never on the session bus
static connection
_connect (GTestDBus *bus)
{
  g_autoptr (GError) error = nullptr;
  const auto flags = GDBusConnectionFlags (
      G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT
      | G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION);
  auto *peer = g_dbus_connection_new_for_address_sync (
      g_test_dbus_get_bus_address (bus), flags, nullptr, nullptr, &error);
  if (!peer)
    throw std::runtime_error (error->message);
  g_dbus_connection_set_exit_on_close (peer, false);
  return connection (peer, g_object_unref);
}

static void
_wait (auto ready)
{
  const auto deadline = g_get_monotonic_time () + 20 * G_TIME_SPAN_SECOND;
  while (!ready ())
    {
      check (g_get_monotonic_time () < deadline, "timed out");
      g_main_context_iteration (nullptr, false);
      g_usleep (200);
    }
}

struct answer
{
  bool finished = false;
  std::string error;
  std::unique_ptr<GVariant, decltype (&g_variant_unref)> body{
    nullptr, g_variant_unref
  };
};

static std::shared_ptr<answer>
_send (GDBusConnection *peer, const char *interface, const char *method,
       GVariant *arguments)
{
  auto result = std::make_shared<answer> ();
  g_dbus_connection_call (
      peer, "org.darktable.service", "/darktable", interface, method,
      arguments, nullptr, G_DBUS_CALL_FLAGS_NO_AUTO_START, -1, nullptr,
      [] (GObject *source, GAsyncResult *reply, gpointer data)
        {
          const std::unique_ptr<std::shared_ptr<answer>> slot (
              static_cast<std::shared_ptr<answer> *> (data));
          g_autoptr (GError) error = nullptr;
          (*slot)->body.reset (g_dbus_connection_call_finish (
              G_DBUS_CONNECTION (source), reply, &error));
          if (error)
            {
              g_autofree char *name = g_dbus_error_get_remote_error (error);
              (*slot)->error
                  = std::string (name ? name : "") + " " + error->message;
            }
          (*slot)->finished = true;
        },
      new std::shared_ptr<answer> (result));
  return result;
}

static std::shared_ptr<answer>
_call (GDBusConnection *peer, const char *method,
       GVariant *arguments = nullptr)
{
  auto result
      = _send (peer, "org.darktable.service.Remote", method, arguments);
  _wait ([&] { return result->finished; });
  return result;
}

static void
_exercise (const profile &paths, GTestDBus *bus)
{
  const auto photo = paths.home / "one.tif";
  write_chart (photo);
  const auto server = _connect (bus), client = _connect (bus);

  catalog_store store (paths.database);
  edit_events events;
  work_queue workers;
  std::function<bool ()> poll;
  automation::main_pump pump ([&] { return poll (); });
  command_service service (store, events, workers, { .wake = pump.remote () });
  poll = [&]
    {
      service.poll ();
      return false;
    };
  std::vector<version_id> shown;
  bool quit = false;
  dbus_host host{ .data_dir = "/data",
                  .config_dir = "/config",
                  .quit = [&] { quit = true; },
                  .open = [&] (version_id id) { shown.push_back (id); } };
#ifdef DT_LUA
  std::optional<automation::lua_runtime> lua;
  lua.emplace (
      service, events,
      automation::lua_options{ .message = [] (auto, const auto &) {} });
  poll = [&]
    {
      if (lua)
        return lua->poll ();
      service.poll ();
      return false;
    };
  host.lua = [&] (const std::string &code, auto receive)
    { lua->run_string (code, std::move (receive)); };
#endif
  std::optional<dbus_service> remote;
  remote.emplace (server.get (), service, std::move (host));
  _wait ([&] { return remote->connected (); });

  const auto opened
      = _call (client.get (), "Open", g_variant_new ("(s)", photo.c_str ()));
  check (opened->error.empty (), opened->error);
  gint32 id = 0;
  g_variant_get (opened->body.get (), "(i)", &id);
  check (id > 0 && find_version (store, version_id{ id })
         && shown == std::vector{ version_id{ id } });
  const auto missing = paths.home / "missing.tif";
  check (_call (client.get (), "Open", g_variant_new ("(s)", missing.c_str ()))
             ->error.starts_with ("org.darktable.Error.failed"));
  check (shown.size () == 1);

  const auto property = [&] (const char *name)
    {
      auto result = _send (
          client.get (), "org.freedesktop.DBus.Properties", "Get",
          g_variant_new ("(ss)", "org.darktable.service.Remote", name));
      _wait ([&] { return result->finished; });
      g_autoptr (GVariant) inner = nullptr;
      g_variant_get (result->body.get (), "(v)", &inner);
      g_autofree char *text = g_variant_print (inner, false);
      return std::string (text);
    };
  check (property ("DataDir") == "'/data'"
         && property ("ConfigDir") == "'/config'");
#ifdef DT_LUA
  check (property ("LuaEnabled") == "true");
  const auto run = [&] (const char *code)
    { return _call (client.get (), "Lua", g_variant_new ("(s)", code)); };
  const auto text = [] (const answer &a)
    {
      const char *s;
      g_variant_get (a.body.get (), "(&s)", &s);
      return std::string (s);
    };
  check (text (*run ("return #darktable.database")) == "1"
         && text (*run ("return nil")).empty ());
  // work that suspends the script delays its answer, not the bus
  check (text (*run (
             "return darktable.command('image_stats', { photo = 1 }).width"))
         == "5");
  const auto conflict = run ("return darktable.command('set_rating', { images "
                             "= { { id = 1, revision = 99 } }, rating = 1 })");
  check (conflict->error.starts_with ("org.darktable.Error.LuaError")
             && conflict->error.find ("conflict") != std::string::npos,
         conflict->error);
  // an interpreter that ends still answers its callers, even without the
  // service object
  const auto pending
      = _send (client.get (), "org.darktable.service.Remote", "Lua",
               g_variant_new ("(s)", "darktable.control.sleep(60000)"));
  const auto until = g_get_monotonic_time () + G_TIME_SPAN_SECOND / 5;
  _wait ([&] { return g_get_monotonic_time () > until; });
  check (!pending->finished);
#else
  check (property ("LuaEnabled") == "false");
#endif
  check (_call (client.get (), "Quit")->error.empty () && quit);
  remote.reset ();
#ifdef DT_LUA
  lua.reset ();
  _wait ([&] { return pending->finished; });
  check (pending->error.find ("closing") != std::string::npos, pending->error);
#endif
}

static void
_callbacks (const profile &paths, GTestDBus *bus)
{
  const auto server = _connect (bus), client = _connect (bus);
  catalog_store store (paths.home / "callbacks.db");
  edit_events events;
  work_queue workers;
  int observed = 0, shown = 0, quits = 0;
  version_id selected{};
  command_service service (store, events, workers);
  service.observe ([&] (const auto &, const reply &) noexcept { ++observed; });
  using completion = std::function<void (bool, const std::string &)>;
  std::function<void (completion)> execute;
  dbus_host host{ .data_dir = "/data",
                  .config_dir = "/config",
                  .quit =
                      [&]
                    {
                      ++quits;
                      throw job_canceled{};
                    },
                  .open =
                      [&] (version_id id)
                    {
                      selected = id;
                      if (++shown == 1)
                        throw catalog_error (1, "cannot show image");
                    },
                  .lua = [&] (const auto &, completion done)
                    { execute (std::move (done)); } };
  std::optional<dbus_service> remote;
  remote.emplace (server.get (), service, std::move (host));
  _wait ([&] { return remote->connected (); });

  const auto open = [&] (const std::filesystem::path &input)
    {
      auto result = _send (client.get (), "org.darktable.service.Remote",
                           "Open", g_variant_new ("(s)", input.c_str ()));
      _wait (
          [&]
            {
              service.poll ();
              return result->finished;
            });
      check (!service.poll ());
      return result;
    };
  const auto a = paths.output / "a.tif", b = paths.output / "b.tif";
  write_flat (a, .25f);
  write_flat (b, .75f);
  const auto folder = open (paths.output);
  gint32 id = 0;
  check (folder->error.empty (), folder->error);
  g_variant_get (folder->body.get (), "(i)", &id);
  check (id > 0 && selected == version_id{ id } && shown == 1 && observed == 1
         && version_location (store, selected) == a
         && location_versions (store, b).size () == 1);
  const auto file = open (b);
  check (file->error.empty (), file->error);
  g_variant_get (file->body.get (), "(i)", &id);
  check (id > 0 && selected == version_id{ id } && shown == 2 && observed == 2
         && version_location (store, selected) == b);
  service.stop ();
  check (open (a)->error.starts_with ("org.darktable.Error.canceled ")
         && shown == 2 && observed == 3);

  const auto invoke = [&] (auto handler)
    {
      execute = handler;
      return _call (client.get (), "Lua", g_variant_new ("(s)", ""));
    };
  const auto failed
      = invoke ([] (completion) { throw std::runtime_error ("before"); });
  check (failed->error.starts_with ("org.darktable.Error.failed ")
         && failed->error.ends_with ("before"));
  struct host_error
  {
  };
  check (invoke ([] (completion) { throw host_error{}; })
             ->error.starts_with ("org.darktable.Error.failed "));
  completion later;
  const auto canceled = invoke (
      [&] (completion done)
        {
          later = std::move (done);
          throw job_canceled{};
        });
  check (canceled->error.starts_with ("org.darktable.Error.canceled "));
  std::exchange (later, {}) (true, "late");
  const auto completed = invoke (
      [] (completion done)
        {
          done (true, "complete");
          throw job_canceled{};
        });
  check (completed->error.empty (), completed->error);
  const char *value;
  g_variant_get (completed->body.get (), "(&s)", &value);
  check (g_str_equal (value, "complete"));
  check (_call (client.get (), "Quit")->error.empty () && quits == 1);

  execute = [&] (completion done) { later = std::move (done); };
  const auto pending = _send (client.get (), "org.darktable.service.Remote",
                              "Lua", g_variant_new ("(s)", ""));
  _wait ([&] { return bool (later); });
  check (!pending->finished);
  remote.reset ();
  later (false, "closing");
  _wait ([&] { return pending->finished; });
  check (pending->error.starts_with ("org.darktable.Error.LuaError ")
         && pending->error.ends_with ("closing"));
}

int
main ()
{
  const profile paths;
  headless ();
  g_test_dbus_unset ();
  auto *bus = g_test_dbus_new (G_TEST_DBUS_NONE);
  g_test_dbus_up (bus);
  int result = 0;
  try
    {
      _exercise (paths, bus);
      _callbacks (paths, bus);
    }
  catch (const std::exception &error)
    {
      std::fprintf (stderr, "%s\n", error.what ());
      result = 1;
    }
  g_test_dbus_down (bus);
  g_object_unref (bus);
  return result;
}
