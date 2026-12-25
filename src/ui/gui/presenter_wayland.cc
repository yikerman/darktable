/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/presenter_wayland.hpp"
#include "color-management-v1-client-protocol.h"
#include "dt_hl_frame_rgb_cpu.h"
#include "dt_hl_layer_f16_cpu.h"
#include "dt_hl_resample_cpu.h"
#include "viewporter-client-protocol.h"

#include <gdk/wayland/gdkwayland.h>
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numeric>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace dt
{
namespace
{
template <auto destroy> struct release
{
  void
  operator() (auto *proxy) const
  {
    destroy (proxy);
  }
};
template <typename T, auto destroy>
using proxy = std::unique_ptr<T, release<destroy>>;

using description_proxy
    = proxy<wp_image_description_v1, wp_image_description_v1_destroy>;

struct compositor
{
  wl_compositor *surfaces = nullptr;
  wl_subcompositor *subsurfaces = nullptr;
  wl_shm *shm = nullptr;
  wp_viewporter *viewports = nullptr;
  wp_color_manager_v1 *colors = nullptr;
  std::uint32_t features = 0, transfers = 0, primaries = 0, intents = 0;
  bool half_float = false;

  bool
  complete () const
  {
    const auto has
        = [] (std::uint32_t set, int bit) { return bool (set >> bit & 1); };
    return surfaces && subsurfaces && shm && viewports && colors && half_float
           && has (features, WP_COLOR_MANAGER_V1_FEATURE_PARAMETRIC)
           && has (features, WP_COLOR_MANAGER_V1_FEATURE_SET_LUMINANCES)
           && has (transfers, WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_EXT_LINEAR)
           && has (primaries, WP_COLOR_MANAGER_V1_PRIMARIES_SRGB)
           && has (primaries, WP_COLOR_MANAGER_V1_PRIMARIES_BT2020);
  }

  std::uint32_t
  intent () const
  {
    // frames reach down to no light at all. without black point compensation
    // a monitor clips every shadow below its own black. perceptual is the
    // one intent that is always there
    for (auto intent : { WP_COLOR_MANAGER_V1_RENDER_INTENT_RELATIVE_BPC,
                         WP_COLOR_MANAGER_V1_RENDER_INTENT_RELATIVE })
      if (intents >> intent & 1)
        return intent;
    return WP_COLOR_MANAGER_V1_RENDER_INTENT_PERCEPTUAL;
  }
};

constexpr wl_shm_listener _formats{
  .format =
      [] (void *data, wl_shm *, std::uint32_t format)
    {
      if (format == WL_SHM_FORMAT_ABGR16161616F)
        static_cast<compositor *> (data)->half_float = true;
    }
};

template <auto member>
void
_supported (void *data, wp_color_manager_v1 *, std::uint32_t value)
{
  if (value < 32)
    static_cast<compositor *> (data)->*member |= 1u << value;
}

constexpr wp_color_manager_v1_listener _capabilities{
  .supported_intent = _supported<&compositor::intents>,
  .supported_feature = _supported<&compositor::features>,
  .supported_tf_named = _supported<&compositor::transfers>,
  .supported_primaries_named = _supported<&compositor::primaries>,
  .done = [] (void *, wp_color_manager_v1 *) {}
};

constexpr wl_registry_listener _globals{
  .global =
      [] (void *data, wl_registry *registry, std::uint32_t name,
          const char *type, std::uint32_t version)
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
  .global_remove = [] (void *, wl_registry *, std::uint32_t) {}
};

// the bindings live as long as GDK's connection, which has no hook to
// release them before it disconnects
const compositor &
_compositor (GdkDisplay *display)
{
  constexpr char key[] = "dt-compositor";
  if (const auto *known = g_object_get_data (G_OBJECT (display), key))
    return *static_cast<const compositor *> (known);
  auto *c = new compositor;
  if (GDK_IS_WAYLAND_DISPLAY (display))
    {
      // a private queue keeps the round trips from dispatching GDK's events
      auto *connection = gdk_wayland_display_get_wl_display (display);
      auto *queue = wl_display_create_queue (connection);
      auto *wrapper
          = static_cast<wl_display *> (wl_proxy_create_wrapper (connection));
      wl_proxy_set_queue (reinterpret_cast<wl_proxy *> (wrapper), queue);
      auto *registry = wl_display_get_registry (wrapper);
      wl_proxy_wrapper_destroy (wrapper);
      wl_registry_add_listener (registry, &_globals, c);
      wl_display_roundtrip_queue (connection, queue); // the globals
      wl_display_roundtrip_queue (connection, queue); // what they support
      wl_registry_destroy (registry);
      for (void *bound : std::initializer_list<void *>{
               c->surfaces, c->subsurfaces, c->shm, c->viewports, c->colors })
        if (bound)
          wl_proxy_set_queue (static_cast<wl_proxy *> (bound), nullptr);
      wl_event_queue_destroy (queue);
    }
  g_object_set_data (G_OBJECT (display), key, c);
  return *c;
}
}

bool
color_managed (GdkDisplay *display)
{
  return _compositor (display).complete ();
}

struct wayland_headroom::state
{
  std::function<void (double)> report;
  proxy<wp_color_management_surface_feedback_v1,
        wp_color_management_surface_feedback_v1_destroy>
      feedback;
  // the preferred description while it is read. only the latest matters
  description_proxy preferred{};
  proxy<wp_image_description_info_v1, wp_image_description_info_v1_destroy>
      info{};
  double reference = 0, maximum = 0, target = 0;

  void query ();
};

void
wayland_headroom::state::query ()
{
  static constexpr auto self
      = [] (void *data) -> state & { return *static_cast<state *> (data); };
  static constexpr wp_image_description_info_v1_listener facts{
    .done =
        [] (void *data, wp_image_description_info_v1 *)
      {
        auto &s = self (data);
        s.info.reset ();
        const auto peak = s.target ? s.target : s.maximum;
        if (s.reference)
          s.report (peak / s.reference);
      },
    .icc_file = [] (void *, wp_image_description_info_v1 *, std::int32_t file,
                    std::uint32_t) { close (file); },
    .primaries = [] (void *, wp_image_description_info_v1 *, std::int32_t,
                     std::int32_t, std::int32_t, std::int32_t, std::int32_t,
                     std::int32_t, std::int32_t, std::int32_t) {},
    .primaries_named
    = [] (void *, wp_image_description_info_v1 *, std::uint32_t) {},
    .tf_power = [] (void *, wp_image_description_info_v1 *, std::uint32_t) {},
    .tf_named = [] (void *, wp_image_description_info_v1 *, std::uint32_t) {},
    .luminances =
        [] (void *data, wp_image_description_info_v1 *, std::uint32_t,
            std::uint32_t maximum, std::uint32_t reference)
      {
        self (data).maximum = maximum;
        self (data).reference = reference;
      },
    .target_primaries
    = [] (void *, wp_image_description_info_v1 *, std::int32_t, std::int32_t,
          std::int32_t, std::int32_t, std::int32_t, std::int32_t, std::int32_t,
          std::int32_t) {},
    .target_luminance
    = [] (void *data, wp_image_description_info_v1 *, std::uint32_t,
          std::uint32_t maximum) { self (data).target = maximum; },
    .target_max_cll
    = [] (void *, wp_image_description_info_v1 *, std::uint32_t) {},
    .target_max_fall
    = [] (void *, wp_image_description_info_v1 *, std::uint32_t) {}
  };
  static constexpr wp_image_description_v1_listener description{
    .failed = [] (void *data, wp_image_description_v1 *, std::uint32_t,
                  const char *) { self (data).preferred.reset (); },
    .ready =
        [] (void *data, wp_image_description_v1 *, std::uint32_t)
      {
        auto &s = self (data);
        s.reference = s.maximum = s.target = 0;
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

wayland_headroom::wayland_headroom (GdkSurface *surface,
                                    std::function<void (double)> report)
    : data (std::make_unique<state> ())
{
  static constexpr wp_color_management_surface_feedback_v1_listener listener{
    .preferred_changed
    = [] (void *data, wp_color_management_surface_feedback_v1 *, std::uint32_t)
      { static_cast<state *> (data)->query (); },
    .preferred_changed2 = nullptr
  };
  data->report = std::move (report);
  data->feedback.reset (wp_color_manager_v1_get_surface_feedback (
      _compositor (gdk_surface_get_display (surface)).colors,
      gdk_wayland_surface_get_wl_surface (surface)));
  wp_color_management_surface_feedback_v1_add_listener (
      data->feedback.get (), &listener, data.get ());
  data->query ();
}

wayland_headroom::~wayland_headroom () = default;

namespace
{
struct buffer
{
  std::shared_ptr<std::uint16_t[]> pixels;
  proxy<wl_buffer, wl_buffer_destroy> handle;
  int width, height;
  bool busy = false;

  buffer (wl_shm *shm, int width, int height) : width (width), height (height)
  {
    const auto stride = width * 4 * sizeof (std::uint16_t);
    const auto size = stride * height;
    const int file = memfd_create ("darktable-frame", MFD_CLOEXEC);
    if (file < 0)
      throw std::bad_alloc ();
    void *data = ftruncate (file, size)
                     ? MAP_FAILED
                     : mmap (nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED,
                             file, 0);
    if (data == MAP_FAILED)
      {
        close (file);
        throw std::bad_alloc ();
      }
    pixels = { static_cast<std::uint16_t *> (data),
               [size] (std::uint16_t *p) { munmap (p, size); } };
    auto *pool = wl_shm_create_pool (shm, file, size);
    handle.reset (wl_shm_pool_create_buffer (pool, 0, width, height, stride,
                                             WL_SHM_FORMAT_ABGR16161616F));
    wl_shm_pool_destroy (pool);
    close (file);
    static constexpr wl_buffer_listener listener{
      .release = [] (void *owner, wl_buffer *)
        { static_cast<buffer *> (owner)->busy = false; }
    };
    wl_buffer_add_listener (handle.get (), &listener, this);
  }
};

// linear light in the primaries of the frame, up to a peak in nits
struct light
{
  dt_colorspaces_color_profile_type_t primaries;
  std::uint32_t peak;
  bool operator== (const light &) const = default;
};

struct placement
{
  double scale, left, top; // of the canvas on its surface
  int width, height;       // of the surface
  graphene_rect_t target;

  bool
  operator== (const placement &p) const
  {
    return scale == p.scale && left == p.left && top == p.top
           && width == p.width && height == p.height
           && graphene_rect_equal (&target, &p.target);
  }
};
}

struct wayland_layer::state
{
  GtkWidget *canvas;
  GdkSurface *parent;
  const compositor &server;
  GdkFrameClock *clock;
  proxy<wl_surface, wl_surface_destroy> surface;
  proxy<wl_subsurface, wl_subsurface_destroy> subsurface;
  proxy<wp_viewport, wp_viewport_destroy> viewport;
  proxy<wp_color_management_surface_v1, wp_color_management_surface_v1_destroy>
      color;
  std::vector<std::unique_ptr<buffer>> buffers{};

  struct described
  {
    light range;
    description_proxy handle;
  };
  std::optional<described> active{}, pending{};
  std::optional<light> refused{};

  struct presentation
  {
    const render_frame *frame;
    light range;
    placement where;
    bool operator== (const presentation &) const = default;
  };
  std::optional<presentation> shown{};
  bool parity = false;

  explicit state (GtkWidget *widget)
      : canvas (widget),
        parent (gtk_native_get_surface (gtk_widget_get_native (widget))),
        server (_compositor (gdk_surface_get_display (parent))),
        clock (gdk_surface_get_frame_clock (parent)),
        surface (wl_compositor_create_surface (server.surfaces))
  {
    auto *below = gdk_wayland_surface_get_wl_surface (parent);
    subsurface.reset (wl_subcompositor_get_subsurface (server.subsurfaces,
                                                       surface.get (), below));
    wl_subsurface_place_below (subsurface.get (), below);
    viewport.reset (
        wp_viewporter_get_viewport (server.viewports, surface.get ()));
    color.reset (
        wp_color_manager_v1_get_surface (server.colors, surface.get ()));
    // GTK keeps the render node of a canvas that only moved, or whose
    // surface changed scale. its own layout handler has run before this one
    g_signal_connect (clock, "layout",
                      G_CALLBACK (+[] (GdkFrameClock *, state *s)
                                    {
                                      if (s->shown
                                          && s->locate (s->shown->where.target)
                                                 != s->shown->where)
                                        gtk_widget_queue_draw (s->canvas);
                                    }),
                      this);
  }

  ~state () { g_signal_handlers_disconnect_by_data (clock, this); }

  placement
  locate (const graphene_rect_t &target) const
  {
    auto *native = gtk_widget_get_native (canvas);
    const graphene_point_t corner{};
    graphene_point_t p;
    double x, y;
    if (!gtk_widget_compute_point (canvas, GTK_WIDGET (native), &corner, &p))
      return {};
    gtk_native_get_surface_transform (native, &x, &y);
    return { gdk_surface_get_scale (parent),
             p.x + x,
             p.y + y,
             gdk_surface_get_width (parent),
             gdk_surface_get_height (parent),
             target };
  }

  void
  describe (light range)
  {
    if ((pending && pending->range == range) || refused == range)
      return;
    static constexpr wp_image_description_v1_listener listener{
      .failed =
          [] (void *data, wp_image_description_v1 *, std::uint32_t,
              const char *message)
        {
          auto &s = *static_cast<state *> (data);
          g_warning ("color managed presentation unavailable: %s", message);
          s.refused = s.pending->range;
          s.pending.reset ();
        },
      .ready =
          [] (void *data, wp_image_description_v1 *, std::uint32_t)
        {
          auto &s = *static_cast<state *> (data);
          s.active = std::exchange (s.pending, {});
          // applies with the next buffer, which is encoded for it
          wp_color_management_surface_v1_set_image_description (
              s.color.get (), s.active->handle.get (), s.server.intent ());
          gtk_widget_queue_draw (s.canvas);
        },
      .ready2 = nullptr
    };
    auto *creator
        = wp_color_manager_v1_create_parametric_creator (server.colors);
    wp_image_description_creator_params_v1_set_tf_named (
        creator, WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_EXT_LINEAR);
    wp_image_description_creator_params_v1_set_primaries_named (
        creator, range.primaries == DT_COLORSPACE_LIN_REC709
                     ? WP_COLOR_MANAGER_V1_PRIMARIES_SRGB
                     : WP_COLOR_MANAGER_V1_PRIMARIES_BT2020);
    // the signal 1 is the peak, so reference white is
    // DT_HDR_REFERENCE_WHITE_NITS / peak
    wp_image_description_creator_params_v1_set_luminances (
        creator, 0, range.peak, DT_HDR_REFERENCE_WHITE_NITS);
    pending.emplace (
        range, description_proxy (
                   wp_image_description_creator_params_v1_create (creator)));
    wp_image_description_v1_add_listener (pending->handle.get (), &listener,
                                          this);
  }

  buffer &
  storage (int width, int height)
  {
    std::erase_if (
        buffers, [&] (const auto &b)
          { return !b->busy && (b->width != width || b->height != height); });
    const auto free = std::ranges::find (buffers, false, &buffer::busy);
    if (free != buffers.end ())
      return **free;
    return *buffers.emplace_back (
        std::make_unique<buffer> (server.shm, width, height));
  }

  bool
  present (const presentation &next)
  {
    // whole device pixels at whole logical positions, which recur every
    // few units under a fractional scale of n/120
    const auto &w = next.where;
    const int unit = 120 / std::gcd (120, int (std::lround (w.scale * 120)));
    const auto edge
        = [&] (double v, auto round) { return int (round (v / unit)) * unit; };
    const auto down = [] (double v) { return std::floor (v); };
    const auto up = [] (double v) { return std::ceil (v); };
    const auto &t = w.target;
    const double x0 = std::max ({ 0., w.left, w.left + t.origin.x }),
                 y0 = std::max ({ 0., w.top, w.top + t.origin.y });
    const double x1
        = std::min ({ double (w.width), w.left + gtk_widget_get_width (canvas),
                      w.left + t.origin.x + t.size.width });
    const double y1 = std::min ({ double (w.height),
                                  w.top + gtk_widget_get_height (canvas),
                                  w.top + t.origin.y + t.size.height });
    if (x0 >= x1 || y0 >= y1)
      return false;
    const pixel_rect area{ edge (x0, down), edge (y0, down),
                           edge (x1, up) - edge (x0, down),
                           edge (y1, up) - edge (y0, down) };
    const auto device
        = [&] (int v) { return int (std::lround (v * w.scale)); };
    const pixel_rect bounds{ device (area.x), device (area.y),
                             device (area.width), device (area.height) };
    // the rounding must not show beyond the window
    const pixel_rect visible{
      int (std::floor (x0 * w.scale)), int (std::floor (y0 * w.scale)),
      int (std::ceil (x1 * w.scale)) - int (std::floor (x0 * w.scale)),
      int (std::ceil (y1 * w.scale)) - int (std::floor (y0 * w.scale))
    };

    auto &target = storage (bounds.width, bounds.height);
    const auto stride = std::size_t (bounds.width) * 4;
    std::memset (target.pixels.get (), 0,
                 stride * bounds.height * sizeof (std::uint16_t));
    encode (next, visible,
            sample_buffer<std::uint16_t>::borrow (
                target.pixels, stride * bounds.height, int (stride), bounds,
                { color_model::rgb, channel_role::alpha })
                .crop (visible));

    wl_subsurface_set_position (subsurface.get (), area.x, area.y);
    wp_viewport_set_destination (viewport.get (), area.width, area.height);
    wl_surface_attach (surface.get (), target.handle.get (), 0, 0);
    wl_surface_damage_buffer (surface.get (), 0, 0, bounds.width,
                              bounds.height);
    // synchronized: this applies with GTK's commit of the same frame
    wl_surface_commit (surface.get ());
    target.busy = true;
    return true;
  }

  void
  encode (const presentation &p, pixel_rect visible,
          sample_buffer<std::uint16_t> output) const
  {
    // device pixel x shows the image at ((x + .5) / scale - left - origin) /
    // zoom
    const auto &pixels = p.frame->pixels;
    const auto r = pixels.bounds ();
    const double zoom = p.where.target.size.width / r.width,
                 scale = p.where.scale * zoom;
    const double x = r.x - (p.where.left + p.where.target.origin.x) / zoom;
    const double y = r.y - (p.where.top + p.where.target.origin.y) / zoom;
    auto sampled = image_buffer::allocate (visible, pixels.format ());
    if (dt_hl_resample_cpu (pixels.raw (), 0, 0, x, y, scale, 1, 0,
                            int (std::ceil (2 / std::min (1., scale))),
                            sampled.raw ()))
      throw std::runtime_error ("cannot sample the displayed frame");
    const float gain = DT_HDR_REFERENCE_WHITE_NITS / float (p.range.peak);
    auto signal = image_buffer::allocate (visible, pixels.format ());
    if (dt_hl_frame_rgb_cpu (sampled.raw (), gain, 0, 0, 0, gain, 0, 0, 0,
                             gain, 1, false, signal.raw ())
        || dt_hl_layer_f16_cpu (signal.raw (), 0, output.raw ()))
      throw std::runtime_error ("cannot encode the displayed frame");
    // the hole carries the coverage
    constexpr std::uint16_t one = 0x3c00;
    for (int j = visible.y; j < visible.y + visible.height; ++j)
      for (int i = visible.x; i < visible.x + visible.width; ++i)
        output (i, j, 3) = one;
  }
};

wayland_layer::wayland_layer (GtkWidget *canvas)
    : data (std::make_unique<state> (canvas))
{
}
wayland_layer::~wayland_layer () = default;

void
wayland_layer::hide ()
{
  auto &s = *data;
  if (!std::exchange (s.shown, {}))
    return;
  wl_surface_attach (s.surface.get (), nullptr, 0, 0);
  wl_surface_commit (s.surface.get ());
}

bool
wayland_layer::draw (GtkSnapshot *snapshot, GdkTexture *texture,
                     const render_frame &frame, const graphene_rect_t &target)
{
  auto &s = *data;
  const light wanted{ frame.encoding, std::uint32_t (std::ceil (
                                          frame.target ().settings.peak)) };
  if (s.active && s.active->range == wanted)
    s.pending.reset ();
  else
    s.describe (wanted);
  // a new peak clips to the old one until its description is ready
  if (!s.active || s.active->range.primaries != wanted.primaries)
    {
      hide ();
      return false;
    }
  const state::presentation next{ &frame, s.active->range, s.locate (target) };
  if (s.shown != next)
    {
      if (!s.present (next))
        {
          hide ();
          return false;
        }
      s.shown = next;
      s.parity = !s.parity;
    }

  // GTK skips the commit of an unchanged scene, and the layer's with it. the
  // mask only covers: its color marks the scene as changed
  const GdkRGBA mask{ float (s.parity), 0, 0, 1 };
  graphene_rect_t around;
  graphene_rect_inset_r (&target, -1, -1, &around);
  gtk_snapshot_push_composite (snapshot, GSK_PORTER_DUFF_DEST_OUT_SOURCE);
  gtk_snapshot_append_color (snapshot, &mask, &around);
  gtk_snapshot_pop (snapshot);
  gtk_snapshot_append_texture (snapshot, texture, &target);
  gtk_snapshot_pop (snapshot);
  return true;
}
}
