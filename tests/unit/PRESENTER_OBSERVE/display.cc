/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/display.hpp"
#include "codecs/input.h"
#include "tests/unit/GTK_NATIVE/screen.h"
#include "tests/unit/support/profile.h"
#include "ui/gtk_ffi.hpp"

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <bit>
#include <filesystem>
#include <fstream>
#include <string_view>
#include <utility>

using namespace dt;

#ifdef DT_COLORD
namespace
{
struct service
{
  gtk::owned<GDBusConnection> bus{ g_bus_get_sync (G_BUS_TYPE_SESSION, nullptr,
                                                   nullptr) };
  std::array<guint, 3> registrations{};
  GThread *owner = g_thread_self ();
  std::string filename;
  bool defer = false;
  GDBusMethodInvocation *pending = nullptr;

  explicit service (std::string path) : filename (std::move (path))
  {
    // only the default display profile, on the test's private session bus
    g_autoptr (GDBusNodeInfo) info = g_dbus_node_info_new_for_xml (
        R"(<node>
        <interface name="org.freedesktop.ColorManager">
          <method name="FindDeviceByProperty">
            <arg type="s" direction="in"/><arg type="s" direction="in"/>
            <arg type="o" direction="out"/>
          </method>
        </interface>
        <interface name="org.freedesktop.ColorManager.Device">
          <property name="DeviceId" type="s" access="read"/>
          <property name="Enabled" type="b" access="read"/>
          <property name="ProfilingInhibitors" type="as" access="read"/>
          <property name="Profiles" type="ao" access="read"/>
        </interface>
        <interface name="org.freedesktop.ColorManager.Profile">
          <property name="ProfileId" type="s" access="read"/>
          <property name="Filename" type="s" access="read"/>
        </interface>
      </node>)",
        nullptr);
    static constexpr GDBusInterfaceVTable table{
      .method_call =
          [] (GDBusConnection *, const char *, const char *, const char *,
              const char *, GVariant *args, GDBusMethodInvocation *reply,
              gpointer data) noexcept
        {
          const char *key, *value;
          g_variant_get (args, "(&s&s)", &key, &value);
          cases::check (std::string_view (key) == "XRANDR_name" && *value);
          auto &daemon = *static_cast<service *> (data);
          cases::check (g_thread_self () == daemon.owner);
          if (daemon.defer)
            {
              daemon.defer = false;
              daemon.pending = reply;
            }
          else
            respond (reply);
        },
      .get_property =
          [] (GDBusConnection *, const char *, const char *, const char *,
              const char *name, GError **, gpointer data) noexcept
        {
          const std::string_view field (name);
          if (field == "Enabled")
            return g_variant_new_boolean (true);
          if (field == "ProfilingInhibitors")
            return g_variant_new_strv (nullptr, 0);
          if (field == "Profiles")
            {
              const char *profile = "/profile";
              return g_variant_new_objv (&profile, 1);
            }
          if (field == "Filename")
            return g_variant_new_string (
                static_cast<service *> (data)->filename.c_str ());
          return g_variant_new_string ("test");
        },
      .set_property = nullptr,
      .padding = {}
    };
    unsigned i = 0;
    for (auto path :
         { "/org/freedesktop/ColorManager", "/monitor", "/profile" })
      {
        registrations[i] = g_dbus_connection_register_object (
            bus.get (), path, info->interfaces[i], &table, this, nullptr,
            nullptr);
        cases::check (registrations[i++]);
      }
    g_autoptr (GVariant) name = g_dbus_connection_call_sync (
        bus.get (), "org.freedesktop.DBus", "/org/freedesktop/DBus",
        "org.freedesktop.DBus", "RequestName",
        g_variant_new ("(su)", "org.freedesktop.ColorManager", 0u),
        G_VARIANT_TYPE ("(u)"), G_DBUS_CALL_FLAGS_NONE, 5000, nullptr,
        nullptr);
    cases::check (name != nullptr);
  }

  ~service ()
  {
    for (auto id : registrations)
      g_dbus_connection_unregister_object (bus.get (), id);
  }

  static void
  respond (GDBusMethodInvocation *reply) noexcept
  {
    g_dbus_method_invocation_return_value (reply,
                                           g_variant_new ("(o)", "/monitor"));
  }
};
}
#endif

static bound_target
_profile (dt_colorspaces_color_profile_type_t type)
{
  return bind_target (
      { DT_COLORSPACE_FILE, "", DT_INTENT_RELATIVE_COLORIMETRIC, 0, 203 },
      builtin_icc (type));
}

int
main ()
{
  cases::profile paths;
  cases::check (g_setenv ("DBUS_SYSTEM_BUS_ADDRESS",
                          g_getenv ("DBUS_SESSION_BUS_ADDRESS"), true));
  gtk_init ();
  const auto fallback
      = bind_target ({ DT_COLORSPACE_LIN_REC709, "",
                       DT_INTENT_RELATIVE_COLORIMETRIC, 0, 203 });
  const auto first = _profile (DT_COLORSPACE_SRGB);
  const auto second = _profile (DT_COLORSPACE_LIN_REC2020);
  const auto file = _profile (DT_COLORSPACE_DISPLAY_P3);

  std::unique_ptr<Display, decltype (&XCloseDisplay)> client (
      XOpenDisplay (nullptr), XCloseDisplay);
  auto *x = client.get ();
  const auto atom = XInternAtom (x, "_ICC_PROFILE", False);
  const auto publish = [&] (std::span<const std::uint8_t> bytes)
    {
      XChangeProperty (x, DefaultRootWindow (x), atom, XA_CARDINAL, 8,
                       PropModeReplace, bytes.data (), bytes.size ());
      XSync (x, False);
    };
#ifdef DT_COLORD
  service daemon ((paths.output / "monitor.icc").string ());
#endif
  auto *window = GTK_WINDOW (gtk_window_new ());
  gtk_window_present (window);
  {
    auto *owner = g_thread_self ();
    bool retired = false;
    window_display display (
        window, fallback,
        [&] (const display_output &)
          {
            cases::check (g_thread_self () == owner);
            if (retired)
              cases::check (display.output ().image != first);
          },
        display_profile_source::xatom);
    const auto &output = display.output ();
    const auto shows = [&] (const bound_target &target)
      { return output.image == target && output.device == target; };
    cases::check (!output.compositor_managed && !output.gamut
                  && shows (fallback));
    cases::check (output.scale
                  == gtk_widget_get_scale_factor (GTK_WIDGET (window)));
    publish (first.profile->bytes ());
    cases::wait ([&] { return shows (first); });
    display.prefer (file, display_profile_source::xatom);
    cases::check (shows (file));
    publish (second.profile->bytes ());
    display.prefer (fallback, display_profile_source::xatom);
    cases::wait ([&] { return shows (second); });
    publish (std::array<std::uint8_t, 3>{ 1, 2, 3 });
    cases::wait ([&] { return shows (fallback); });
    publish (first.profile->bytes ());
    cases::wait ([&] { return shows (first); });
#ifdef DT_COLORD
    const auto bytes = second.profile->bytes ();
    std::ofstream (daemon.filename, std::ios::binary)
        .write (std::bit_cast<const char *> (bytes.data ()), bytes.size ());
    display.prefer (fallback);
    cases::wait ([&] { return shows (second); });
    std::ofstream (daemon.filename) << "invalid";
    publish (first.profile->bytes ());
    cases::wait ([&] { return shows (first); });
    display.prefer (fallback, display_profile_source::colord);
    cases::wait ([&] { return shows (fallback); });

    // delaying the reply across a source change must not revive the old atom
    daemon.defer = true;
    display.prefer (fallback);
    cases::wait ([&] { return daemon.pending; });
    publish (second.profile->bytes ());
    display.prefer (fallback, display_profile_source::xatom);
    cases::wait ([&] { return shows (second); });
    retired = true;
    service::respond (std::exchange (daemon.pending, nullptr));
    std::filesystem::remove (daemon.filename);
    display.prefer (fallback, display_profile_source::colord);
    cases::wait ([&] { return shows (fallback); });
    display.prefer (fallback);
    cases::wait ([&] { return shows (second); });
    daemon.defer = true;
    publish (first.profile->bytes ());
    cases::wait ([&] { return daemon.pending; });
#else
    display.prefer (fallback, display_profile_source::colord);
    publish (second.profile->bytes ());
    cases::wait ([&] { return shows (second); });
#endif
  }
  gtk_window_destroy (window);
#ifdef DT_COLORD
  service::respond (daemon.pending);
#endif
}
