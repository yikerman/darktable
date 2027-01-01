/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/automation/dbus.hpp"

#include <atomic>
#include <exception>
#include <gio/gio.h>
#include <limits>
#include <string_view>
#include <utility>

namespace dt
{
using namespace automation;

struct dbus_service::state
{
  command_service &commands;
  dbus_host host;
  GDBusConnection *connection;
  GDBusNodeInfo *interface = nullptr;
  guint object = 0, name = 0;
  bool owned = false;

  static void call (GDBusConnection *, const char *, const char *,
                    const char *, const char *method, GVariant *arguments,
                    GDBusMethodInvocation *invocation, gpointer data) noexcept;
  static void opened (GDBusMethodInvocation *invocation, const reply &r,
                      const std::weak_ptr<state> &weak) noexcept;
  static GVariant *property (GDBusConnection *, const char *, const char *,
                             const char *, const char *name, GError **,
                             gpointer data) noexcept;
};

static std::string
_interface (bool lua)
{
  std::string xml
      = "<node><interface name='org.darktable.service.Remote'>"
        "<method name='Quit'/>"
        "<method name='Open'><arg type='s' name='FileName' direction='in'/>"
        "<arg type='i' name='id' direction='out'/></method>";
  if (lua)
    xml += "<method name='Lua'><arg type='s' name='Command' direction='in'/>"
           "<arg type='s' name='Result' direction='out'/></method>";
  return xml
         + "<property type='s' name='DataDir' access='read'/>"
           "<property type='s' name='ConfigDir' access='read'/>"
           "<property type='b' name='LuaEnabled' "
           "access='read'/></interface></node>";
}

static void
_return_text (GDBusMethodInvocation *invocation,
              const std::string &text) noexcept
{
  g_autofree char *safe = g_utf8_make_valid (text.data (), text.size ());
  g_dbus_method_invocation_return_value (invocation,
                                         g_variant_new ("(s)", safe));
}

static void
_return_error (GDBusMethodInvocation *invocation, const char *name,
               std::string_view text) noexcept
{
  g_autofree char *safe = g_utf8_make_valid (text.data (), text.size ());
  g_dbus_method_invocation_return_dbus_error (invocation, name, safe);
}

static void
_report_exception (GDBusMethodInvocation *invocation) noexcept
{
  const auto report = [invocation] (const char *name, const char *message)
    {
      if (invocation)
        _return_error (invocation, name, message);
      else
        g_printerr ("darktable: D-Bus: %s\n", message);
    };
  try
    {
      throw;
    }
  catch (const job_canceled &)
    {
      report ("org.darktable.Error.canceled", "canceled");
    }
  catch (const std::exception &error)
    {
      report ("org.darktable.Error.failed", error.what ());
    }
  catch (...)
    {
      report ("org.darktable.Error.failed", "unexpected automation error");
    }
}

void
dbus_service::state::opened (GDBusMethodInvocation *invocation, const reply &r,
                             const std::weak_ptr<state> &weak) noexcept
try
  {
    const auto *body = r.body.as<record> ();
    const auto *images = body ? body->at ("images").as<list> () : nullptr;
    if (!images || images->empty ())
      {
        const auto status
            = r.status == outcome::completed ? outcome::invalid : r.status;
        const auto name
            = std::string ("org.darktable.Error.") + outcome_name (status);
        return _return_error (invocation, name.c_str (), r.message);
      }
    const auto id = *images->front ().as<std::int64_t> ();
    if (id > std::numeric_limits<gint32>::max ())
      return _return_error (invocation, "org.darktable.Error.failed",
                            "the image ID does not fit this interface");
    g_dbus_method_invocation_return_value (std::exchange (invocation, nullptr),
                                           g_variant_new ("(i)", gint32 (id)));
    if (const auto self = weak.lock (); self && self->host.open)
      self->host.open (version_id{ id });
  }
catch (...)
  {
    _report_exception (invocation);
  }

void
dbus_service::state::call (GDBusConnection *, const char *, const char *,
                           const char *, const char *method,
                           GVariant *arguments,
                           GDBusMethodInvocation *invocation,
                           gpointer data) noexcept
{
  using slot = std::atomic<GDBusMethodInvocation *>;
  std::shared_ptr<slot> pending;
  try
    {
      // a reply can close the application, and this object with it
      const auto self = static_cast<dbus_service *> (data)->data;
      if (g_str_equal (method, "Quit"))
        {
          if (!self->host.quit)
            return _return_error (
                invocation, "org.darktable.Error.unavailable",
                "Quit is unavailable - no application to close");
          g_dbus_method_invocation_return_value (
              std::exchange (invocation, nullptr), nullptr);
          self->host.quit ();
          return;
        }

      // a host can invoke or retain the receiver before throwing. only one
      // path can consume GLib's invocation
      pending = std::make_shared<slot> (invocation);
      const char *text;
      g_variant_get (arguments, "(&s)", &text);
      if (g_str_equal (method, "Lua"))
        {
          self->host.lua (
              text,
              [pending] (bool succeeded, const std::string &result) noexcept
                {
                  if (auto *call = pending->exchange (nullptr))
                    {
                      if (succeeded)
                        _return_text (call, result);
                      else
                        _return_error (call, "org.darktable.Error.LuaError",
                                       result);
                    }
                });
          return;
        }

      self->commands.submit (
          "import_images", { { "paths", list{ text } } },
          [pending, weak = std::weak_ptr (self)] (const reply &r) noexcept
            {
              if (auto *call = pending->exchange (nullptr))
                opened (call, r, weak);
            });
    }
  catch (...)
    {
      _report_exception (pending ? pending->exchange (nullptr) : invocation);
    }
}

GVariant *
dbus_service::state::property (GDBusConnection *, const char *, const char *,
                               const char *, const char *name, GError **,
                               gpointer data) noexcept
{
  const auto &host = static_cast<dbus_service *> (data)->data->host;
  if (g_str_equal (name, "LuaEnabled"))
    return g_variant_new_boolean (bool (host.lua));
  return g_variant_new_string (
      (g_str_equal (name, "DataDir") ? host.data_dir : host.config_dir)
          .c_str ());
}

dbus_service::dbus_service (GDBusConnection *connection,
                            command_service &commands, dbus_host host)
    : data (std::make_shared<state> (commands, std::move (host), connection))
{
  g_autoptr (GError) error = nullptr;
  data->interface = g_dbus_node_info_new_for_xml (
      _interface (bool (data->host.lua)).c_str (), &error);
  if (!data->interface)
    throw std::logic_error (error->message);
  static const GDBusInterfaceVTable table{
    state::call, state::property, nullptr, {}
  };
  data->object = g_dbus_connection_register_object (
      connection, "/darktable", data->interface->interfaces[0], &table, this,
      nullptr, &error);
  if (!data->object)
    {
      g_dbus_node_info_unref (data->interface);
      throw std::runtime_error (error->message);
    }
  g_object_ref (connection);
  g_dbus_connection_set_exit_on_close (connection, false);
  data->name = g_bus_own_name_on_connection (
      connection, "org.darktable.service", G_BUS_NAME_OWNER_FLAGS_NONE,
      [] (GDBusConnection *, const char *, gpointer p) noexcept
        { static_cast<state *> (p)->owned = true; },
      [] (GDBusConnection *, const char *, gpointer p) noexcept
        { static_cast<state *> (p)->owned = false; }, data.get (), nullptr);
}

dbus_service::~dbus_service ()
{
  g_bus_unown_name (data->name);
  g_dbus_connection_unregister_object (data->connection, data->object);
  g_dbus_node_info_unref (data->interface);
  g_object_unref (data->connection);
}

bool
dbus_service::connected () const
{
  return data->owned;
}
}
