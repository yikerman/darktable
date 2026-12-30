/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/presenter_wayland.hpp"
#include "dt_hl_frame_rgb_cpu.h"
#include "dt_hl_layer_f16_cpu.h"
#include "dt_hl_print_paper_cpu.h"
#include "dt_hl_resample_cpu.h"
#include "ui/gtk_ffi.hpp"
#include "ui/platform/wayland.hpp"

#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <exception>
#include <numeric>
#include <optional>
#include <stdexcept>
#include <utility>

namespace dt
{
using platform::proxy, platform::description_proxy;

bool
wayland_layer::supported (GdkDisplay *display)
{
  return platform::wayland (display).complete ();
}

namespace
{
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
  int canvas_width, canvas_height;
  bool operator== (const placement &) const = default;
};

struct presentation
{
  std::shared_ptr<const render_frame> frame;
  light range;
  placement where;
  pixel_point origin;
  double zoom;
  bool operator== (const presentation &) const = default;
};

// one immutable file per commit. only the worker ever maps it for writing
struct backing
{
  pixel_rect area, bounds;
  const int fd = memfd_create ("darktable-frame", MFD_CLOEXEC);

  backing (pixel_rect area, pixel_rect bounds) : area (area), bounds (bounds)
  {
  }
  backing (const backing &) = delete;
  ~backing ()
  {
    if (fd >= 0)
      close (fd);
  }

  std::size_t
  stride () const
  {
    return std::size_t (bounds.width) * 4 * sizeof (std::uint16_t);
  }
  std::size_t
  size () const
  {
    return stride () * bounds.height;
  }
};

std::unique_ptr<backing>
_prepare (const presentation &next, GCancellable *stop)
{
  // whole device pixels at whole logical positions, which recur every
  // few units under a fractional scale of n/120
  const auto &w = next.where;
  const int unit = 120 / std::gcd (120, int (std::lround (w.scale * 120)));
  const auto edge
      = [&] (double v, auto round) { return int (round (v / unit)) * unit; };
  const auto down = [] (double v) { return std::floor (v); };
  const auto up = [] (double v) { return std::ceil (v); };
  const auto bounds_px = next.frame->pixels.bounds ();
  const auto left = w.left + next.origin.x, top = w.top + next.origin.y;
  const double x0 = std::max ({ 0., w.left, left }),
               y0 = std::max ({ 0., w.top, top });
  const double x1 = std::min ({ double (w.width), w.left + w.canvas_width,
                                left + bounds_px.width * next.zoom });
  const double y1 = std::min ({ double (w.height), w.top + w.canvas_height,
                                top + bounds_px.height * next.zoom });
  if (x0 >= x1 || y0 >= y1)
    return {};
  const pixel_rect area{ edge (x0, down), edge (y0, down),
                         edge (x1, up) - edge (x0, down),
                         edge (y1, up) - edge (y0, down) };
  const auto device = [&] (int v) { return int (std::lround (v * w.scale)); };
  const pixel_rect bounds{ device (area.x), device (area.y),
                           device (area.width), device (area.height) };
  // the rounding must not show beyond the window
  const pixel_rect visible{
    int (std::floor (x0 * w.scale)), int (std::floor (y0 * w.scale)),
    int (std::ceil (x1 * w.scale)) - int (std::floor (x0 * w.scale)),
    int (std::ceil (y1 * w.scale)) - int (std::floor (y0 * w.scale))
  };

  auto file = std::make_unique<backing> (area, bounds);
  const auto size = file->size ();
  if (file->fd < 0 || size > INT_MAX || ftruncate (file->fd, size))
    throw std::bad_alloc ();
  auto *data
      = mmap (nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, file->fd, 0);
  if (data == MAP_FAILED)
    throw std::bad_alloc ();
  auto output = sample_buffer<std::uint16_t>::borrow (
                    { static_cast<std::uint16_t *> (data),
                      [size] (std::uint16_t *p) { munmap (p, size); } },
                    size / sizeof (std::uint16_t), bounds.width * 4, bounds,
                    { color_model::rgb, channel_role::alpha })
                    .crop (visible);

  // a private Halide descriptor shares the immutable host samples
  const auto pixels = next.frame->pixels.crop (bounds_px);
  const double scale = w.scale * next.zoom;
  const double x = bounds_px.x - left / next.zoom;
  const double y = bounds_px.y - top / next.zoom;
  auto sampled = image_buffer::allocate (visible, pixels.format ());
  if (dt_hl_resample_cpu (pixels.raw (), 0, 0, x, y, scale, 1, 0,
                          int (std::ceil (2 / std::min (1., scale))),
                          sampled.raw ()))
    throw std::runtime_error ("cannot sample the displayed frame");
  if (g_cancellable_is_cancelled (stop))
    return {};
  const float gain = DT_HDR_REFERENCE_WHITE_NITS / float (next.range.peak);
  auto signal = image_buffer::allocate (visible, pixels.format ());
  // the GTK mask carries the coverage. the non-compositing path of
  // print_paper leaves RGB alone and makes this layer opaque
  if (dt_hl_frame_rgb_cpu (sampled.raw (), gain, 0, 0, 0, gain, 0, 0, 0, gain,
                           1, false, signal.raw ())
      || dt_hl_print_paper_cpu (signal.raw (), false, sampled.raw ())
      || dt_hl_layer_f16_cpu (sampled.raw (), 0, output.raw ()))
    throw std::runtime_error ("cannot encode the displayed frame");
  return file;
}

// keep one job slot through unmap and remap. even a canceled kernel
// occupies it until the completion wakes the canvas for the latest frame
struct preparation
{
  const presentation request;
  gtk::owned<GCancellable> running{ g_cancellable_new () };
  std::unique_ptr<backing> ready{};

  void
  start (GtkWidget *canvas)
  {
    struct work
    {
      const presentation input;
      std::unique_ptr<backing> result{};
      std::exception_ptr error{};
    };
    auto job = std::make_unique<work> (request);
    auto *input = job.get ();
    std::shared_ptr<GApplication> keep;
    auto *window = GTK_WINDOW (gtk_widget_get_root (canvas));
    auto *app = G_APPLICATION (gtk_window_get_application (window));
    if (app)
      {
        // the last window can close during a Halide call
        g_application_hold (app);
        keep = { app, g_application_release };
      }
    gtk::async (
        [widget = gtk::weak (canvas), keep,
         job = std::move (job)] (GObject *, GAsyncResult *reply)
          {
            if (!widget)
              return;
            auto *canvas = widget.get ();
            if (g_task_propagate_boolean (G_TASK (reply), nullptr))
              {
                auto &slot = *gtk::attached<preparation> (canvas);
                // keep a failed request until it changes. redrawing the
                // texture must not retry a failed allocation
                slot.running.reset ();
                if (job->error)
                  std::rethrow_exception (job->error);
                slot.ready = std::move (job->result);
              }
            else
              gtk::detach<preparation> (canvas);
            if (gtk_widget_get_mapped (canvas))
              gtk_widget_queue_draw (canvas);
          },
        [&] (GAsyncReadyCallback callback, gpointer data)
          {
            gtk::owned<GTask> task (
                g_task_new (app, running.get (), callback, data));
            g_task_set_task_data (task.get (), input, nullptr);
            g_task_run_in_thread (
                task.get (),
                [] (GTask *task, gpointer, gpointer payload,
                    GCancellable *stop) noexcept
                  {
                    if (g_task_return_error_if_cancelled (task))
                      return;
                    auto &job = *static_cast<work *> (payload);
                    try
                      {
                        job.result = _prepare (job.input, stop);
                      }
                    catch (...)
                      {
                        job.error = std::current_exception ();
                      }
                    g_task_return_boolean (task, true);
                  });
          });
  }
};
}

struct wayland_layer::state
{
  GtkWidget *canvas;
  GdkSurface *parent;
  const platform::compositor &server;
  gtk::connection layout{};
  proxy<wl_surface, wl_surface_destroy> surface;
  proxy<wl_subsurface, wl_subsurface_destroy> subsurface;
  proxy<wp_viewport, wp_viewport_destroy> viewport;
  proxy<wp_color_management_surface_v1, wp_color_management_surface_v1_destroy>
      color;
  using buffer = proxy<wl_buffer, wl_buffer_destroy>;
  std::array<buffer, 2> submitted{};

  struct described
  {
    light range;
    description_proxy handle;
  };
  std::optional<described> active{}, pending{};
  std::optional<light> refused{};

  std::optional<presentation> shown{};
  bool parity = false;

  explicit state (GtkWidget *widget)
      : canvas (widget),
        parent (gtk_native_get_surface (gtk_widget_get_native (widget))),
        server (platform::wayland (gdk_surface_get_display (parent))),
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
    layout = gtk::connect (gdk_surface_get_frame_clock (parent), "layout",
                           [this, last = locate ()] () mutable
                             {
                               const auto where = locate ();
                               if (std::exchange (last, where) != where)
                                 gtk_widget_queue_draw (canvas);
                             });
  }

  placement
  locate () const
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
             gtk_widget_get_width (canvas),
             gtk_widget_get_height (canvas) };
  }

  presentation
  request (const std::shared_ptr<const render_frame> &frame,
           pixel_point origin, double zoom) const
  {
    const light range{ frame->encoding, std::uint32_t (std::ceil (
                                            frame->target ().settings.peak)) };
    return { frame, range, locate (), origin, zoom };
  }

  void
  cancel ()
  {
    if (auto *job = gtk::attached<preparation> (canvas))
      {
        if (job->running)
          g_cancellable_cancel (job->running.get ());
        else
          gtk::detach<preparation> (canvas);
      }
  }

  void
  clear ()
  {
    if (!std::exchange (shown, {}))
      return;
    wl_surface_attach (surface.get (), nullptr, 0, 0);
    wl_surface_commit (surface.get ());
  }

  void
  describe (light range)
  {
    if ((pending && pending->range == range) || refused == range)
      return;
    static constexpr wp_image_description_v1_listener listener{
      .failed =
          [] (void *data, wp_image_description_v1 *, std::uint32_t,
              const char *message) noexcept
        {
          auto &s = *static_cast<state *> (data);
          g_warning ("color managed presentation unavailable: %s", message);
          s.refused = s.pending->range;
          s.pending.reset ();
        },
      .ready =
          [] (void *data, wp_image_description_v1 *, std::uint32_t) noexcept
        {
          auto &s = *static_cast<state *> (data);
          s.active = std::exchange (s.pending, {});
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

  void
  present (buffer &slot, const backing &frame)
  {
    const auto &area = frame.area;
    const auto &bounds = frame.bounds;
    auto *pool = wl_shm_create_pool (server.shm, frame.fd, frame.size ());
    slot.reset (wl_shm_pool_create_buffer (pool, 0, bounds.width,
                                           bounds.height, frame.stride (),
                                           WL_SHM_FORMAT_ABGR16161616F));
    wl_shm_pool_destroy (pool);
    static constexpr wl_buffer_listener listener{
      .release =
          [] (void *owner, wl_buffer *released) noexcept
        {
          auto &s = *static_cast<state *> (owner);
          std::ranges::find (s.submitted, released, &buffer::get)->reset ();
          if (const auto *work = gtk::attached<preparation> (s.canvas);
              work && work->ready)
            gtk_widget_queue_draw (s.canvas);
        }
    };
    wl_buffer_add_listener (slot.get (), &listener, this);
    wp_color_management_surface_v1_set_image_description (
        color.get (), active->handle.get (), server.intent ());
    wl_subsurface_set_position (subsurface.get (), area.x, area.y);
    wp_viewport_set_destination (viewport.get (), area.width, area.height);
    wl_surface_attach (surface.get (), slot.get (), 0, 0);
    wl_surface_damage_buffer (surface.get (), 0, 0, bounds.width,
                              bounds.height);
    // synchronized: this applies with GTK's commit of the same frame
    wl_surface_commit (surface.get ());
    parity = !parity;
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
  s.pending.reset ();
  s.cancel ();
  s.clear ();
}

void
wayland_layer::prepare (const std::shared_ptr<const render_frame> &frame,
                        pixel_point origin, double zoom)
{
  auto &s = *data;
  const auto next = s.request (frame, origin, zoom);
  if (auto *job = gtk::attached<preparation> (s.canvas))
    {
      if (job->request == next)
        return;
      s.cancel ();
    }
  if (s.active && s.active->range == next.range)
    s.pending.reset ();
  else
    s.describe (next.range);
  if (s.shown != next && !gtk::attached<preparation> (s.canvas))
    gtk::attach<preparation> (s.canvas, next).start (s.canvas);
}

bool
wayland_layer::draw (GtkSnapshot *snapshot, GdkTexture *texture,
                     const std::shared_ptr<const render_frame> &frame,
                     const graphene_rect_t &target, pixel_point origin,
                     double zoom)
{
  auto &s = *data;
  const auto next = s.request (frame, origin, zoom);
  if (s.shown != next)
    {
      auto *job = gtk::attached<preparation> (s.canvas);
      const auto slot
          = std::ranges::find (s.submitted, nullptr, &state::buffer::get);
      if (!job || job->request != next || !job->ready || !s.active
          || s.active->range != next.range || slot == s.submitted.end ())
        {
          s.clear ();
          return false;
        }
      s.present (*slot, *job->ready);
      s.shown = next;
      gtk::detach<preparation> (s.canvas);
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
