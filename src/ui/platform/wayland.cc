/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/platform/wayland.hpp"
#include "ui/gtk_ffi.hpp"
#include "ui/platform/display.hpp"

#include <string_view>
#include <unistd.h>
#include <utility>

namespace dt::platform
{
namespace
{
constexpr wl_shm_listener _formats{
  .format =
      [] (void *data, wl_shm *, std::uint32_t format) noexcept
    {
      if (format == WL_SHM_FORMAT_ABGR16161616F)
        static_cast<compositor *> (data)->half_float = true;
    }
};

template <auto member>
void
_supported (void *data, wp_color_manager_v1 *, std::uint32_t value) noexcept
{
  if (value < 32)
    static_cast<compositor *> (data)->*member |= 1u << value;
}

constexpr wp_color_manager_v1_listener _capabilities{
  .supported_intent = _supported<&compositor::intents>,
  .supported_feature = _supported<&compositor::features>,
  .supported_tf_named = _supported<&compositor::transfers>,
  .supported_primaries_named = _supported<&compositor::primaries>,
  .done = [] (void *, wp_color_manager_v1 *) noexcept {}
};

constexpr wl_registry_listener _globals{
  .global =
      [] (void *data, wl_registry *registry, std::uint32_t name,
          const char *type, std::uint32_t version) noexcept
    {
      auto &c = *static_cast<compositor *> (data);
      const auto bind
          = [&]<typename T> (T *&slot, const wl_interface &interface,
                             std::uint32_t wanted)
        {
          if (slot || std::string_view (type) != interface.name
              || version < wanted)
            return false;
          slot = static_cast<T *> (
              wl_registry_bind (registry, name, &interface, wanted));
          return true;
        };
      bind (c.surfaces, wl_compositor_interface, 4);
      bind (c.subsurfaces, wl_subcompositor_interface, 1);
      bind (c.viewports, wp_viewporter_interface, 1);
      if (bind (c.shm, wl_shm_interface, 1))
        wl_shm_add_listener (c.shm, &_formats, data);
      if (bind (c.colors, wp_color_manager_v1_interface, 1))
        wp_color_manager_v1_add_listener (c.colors, &_capabilities, data);
    },
  .global_remove = [] (void *, wl_registry *, std::uint32_t) noexcept {}
};

}

// the bindings live as long as GDK's connection, which has no hook to
// release them before it disconnects
const compositor &
wayland (GdkDisplay *display)
{
  if (const auto *known = gtk::attached<compositor> (display))
    return *known;
  auto &c = gtk::attach<compositor> (display);
  if (GDK_IS_WAYLAND_DISPLAY (display))
    {
      // a private queue keeps the round trips from dispatching GDK's events
      auto *connection = gdk_wayland_display_get_wl_display (display);
      auto *queue = wl_display_create_queue (connection);
      auto *wrapper = wl_proxy_create_wrapper (connection);
      wl_proxy_set_queue (static_cast<wl_proxy *> (wrapper), queue);
      auto *registry
          = wl_display_get_registry (static_cast<wl_display *> (wrapper));
      wl_proxy_wrapper_destroy (wrapper);
      wl_registry_add_listener (registry, &_globals, &c);
      wl_display_roundtrip_queue (connection, queue); // the globals
      wl_display_roundtrip_queue (connection, queue); // what they support
      wl_registry_destroy (registry);
      for (void *bound : std::initializer_list<void *>{
               c.surfaces, c.subsurfaces, c.shm, c.viewports, c.colors })
        if (bound)
          wl_proxy_set_queue (static_cast<wl_proxy *> (bound), nullptr);
      wl_event_queue_destroy (queue);
    }
  return c;
}

namespace
{
struct feedback_state
{
  report publish;
  proxy<wp_color_management_surface_feedback_v1,
        wp_color_management_surface_feedback_v1_destroy>
      feedback;
  // the preferred description while it is read. only the latest matters
  description_proxy preferred{};
  proxy<wp_image_description_info_v1, wp_image_description_info_v1_destroy>
      info{};
  double reference = 0, maximum = 0, target = 0;

  std::optional<display_gamut> primaries{}, gamut{};

  void query ();
};

void
feedback_state::query ()
{
  static constexpr auto self = [] (void *data) noexcept -> feedback_state &
    { return *static_cast<feedback_state *> (data); };
  static constexpr auto xy
      = [] (std::int32_t rx, std::int32_t ry, std::int32_t gx, std::int32_t gy,
            std::int32_t bx, std::int32_t by, std::int32_t wx, std::int32_t wy)
    {
      return display_gamut{ rx / 1e6, ry / 1e6, gx / 1e6, gy / 1e6,
                            bx / 1e6, by / 1e6, wx / 1e6, wy / 1e6 };
    };
  static constexpr wp_image_description_info_v1_listener facts{
    .done
    = gtk::entry<+[] (void *data, wp_image_description_info_v1 *)
                   {
                     auto &s = self (data);
                     s.info.reset ();
                     const auto peak = s.target ? s.target : s.maximum;
                     s.publish (managed{ s.reference ? peak / s.reference : 1,
                                         s.gamut ? s.gamut : s.primaries });
                   }>,
    .icc_file = [] (void *, wp_image_description_info_v1 *, std::int32_t file,
                    std::uint32_t) noexcept { close (file); },
    .primaries
    = [] (void *data, wp_image_description_info_v1 *, std::int32_t rx,
          std::int32_t ry, std::int32_t gx, std::int32_t gy, std::int32_t bx,
          std::int32_t by, std::int32_t wx, std::int32_t wy) noexcept
      { self (data).primaries = xy (rx, ry, gx, gy, bx, by, wx, wy); },
    .primaries_named
    = [] (void *, wp_image_description_info_v1 *, std::uint32_t) noexcept {},
    .tf_power
    = [] (void *, wp_image_description_info_v1 *, std::uint32_t) noexcept {},
    .tf_named
    = [] (void *, wp_image_description_info_v1 *, std::uint32_t) noexcept {},
    .luminances =
        [] (void *data, wp_image_description_info_v1 *, std::uint32_t,
            std::uint32_t maximum, std::uint32_t reference) noexcept
      {
        self (data).maximum = maximum;
        self (data).reference = reference;
      },
    .target_primaries
    = [] (void *data, wp_image_description_info_v1 *, std::int32_t rx,
          std::int32_t ry, std::int32_t gx, std::int32_t gy, std::int32_t bx,
          std::int32_t by, std::int32_t wx, std::int32_t wy) noexcept
      { self (data).gamut = xy (rx, ry, gx, gy, bx, by, wx, wy); },
    .target_luminance
    = [] (void *data, wp_image_description_info_v1 *, std::uint32_t,
          std::uint32_t maximum) noexcept { self (data).target = maximum; },
    .target_max_cll
    = [] (void *, wp_image_description_info_v1 *, std::uint32_t) noexcept {},
    .target_max_fall
    = [] (void *, wp_image_description_info_v1 *, std::uint32_t) noexcept {}
  };
  static constexpr wp_image_description_v1_listener description{
    .failed = gtk::entry<+[] (void *data, wp_image_description_v1 *,
                              std::uint32_t, const char *)
                           {
                             auto &s = self (data);
                             s.preferred.reset ();
                             s.publish (managed{});
                           }>,
    .ready =
        [] (void *data, wp_image_description_v1 *, std::uint32_t) noexcept
      {
        auto &s = self (data);
        s.reference = s.maximum = s.target = 0;
        s.primaries.reset ();
        s.gamut.reset ();
        s.info.reset (
            wp_image_description_v1_get_information (s.preferred.get ()));
        wp_image_description_info_v1_add_listener (s.info.get (), &facts,
                                                   data);
        s.preferred.reset ();
      },
    .ready2 = nullptr // since version 2, and version 1 is bound
  };
  info.reset ();
  preferred.reset (
      wp_color_management_surface_feedback_v1_get_preferred_parametric (
          feedback.get ()));
  wp_image_description_v1_add_listener (preferred.get (), &description, this);
}

}

observer
observe_wayland (GdkSurface *surface, report publish)
{
  const auto &server = wayland (gdk_surface_get_display (surface));
  if (!server.complete ())
    return {};
  auto data = std::make_unique<feedback_state> ();
  static constexpr wp_color_management_surface_feedback_v1_listener listener{
    .preferred_changed
    = [] (void *data, wp_color_management_surface_feedback_v1 *,
          std::uint32_t) noexcept
      { static_cast<feedback_state *> (data)->query (); },
    .preferred_changed2 = nullptr
  };
  data->publish = std::move (publish);
  data->feedback.reset (wp_color_manager_v1_get_surface_feedback (
      server.colors, gdk_wayland_surface_get_wl_surface (surface)));
  wp_color_management_surface_feedback_v1_add_listener (
      data->feedback.get (), &listener, data.get ());
  data->publish (managed{});
  return [data = std::move (data)] (display_profile_source)
    { data->query (); };
}
}
