/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/input.h"
#include "runtime/frame_output.h"
#include "screen.h"
#include "tests/unit/support/edits.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/display.hpp"
#include "ui/gui/presenter.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <source_location>
#include <vector>

using namespace dt;
using cases::check, cases::wait;

using rgb = std::array<float, 3>;

struct view
{
  std::shared_ptr<render_view> receiver;
  GtkWidget *canvas;
  GtkWindow *window;
  std::unique_ptr<window_display> display;
  const char *connector;
  double scale;

  view (int id, const char *connector, double scale)
      : receiver (std::make_shared<render_view> (session_id{ 1 },
                                                 view_id{ unsigned (id) })),
        canvas (image_canvas (connector, receiver)),
        window (GTK_WINDOW (gtk_window_new ())), connector (connector),
        scale (scale)
  {
    gtk_window_set_decorated (window, false);
    gtk_window_set_child (window, canvas);
    display = std::make_unique<window_display> (
        window,
        bind_target ({ DT_COLORSPACE_LIN_REC709, "",
                       DT_INTENT_RELATIVE_COLORIMETRIC, 0, 203 }),
        [] (const auto &) {});
    gtk_window_fullscreen_on_monitor (window, cases::monitor (connector));
    gtk_window_present (window);
    wait (
        [&]
          {
            return gtk_widget_get_width (canvas)
                       == int (std::ceil (1024 / scale))
                   && display->output ().scale == scale;
          });
  }

  void
  show (const request_ptr &request, int width, int height, auto color,
        float peak = 203)
  {
    auto pixels = image_buffer::allocate (
        { 0, 0, width, height }, { color_model::rgb, channel_role::alpha });
    for (int y = 0; y < height; ++y)
      for (int x = 0; x < width; ++x)
        {
          const rgb v = color (x, y);
          for (int c = 0; c < 4; ++c)
            pixels (x, y, c) = c == 3 ? 1.f : v[c];
        }
    const auto target
        = bind_target ({ DT_COLORSPACE_LIN_REC2020, "",
                         DT_INTENT_RELATIVE_COLORIMETRIC, 0, peak });
    check (receiver->accept (
        receiver->request (request),
        std::make_shared<const render_frame> (
            render_frame{ pixels, request->delivery, display_targets{ target },
                          DT_COLORSPACE_LIN_REC2020 })));
    check (present_canvas (canvas));
  }

  bool
  managed () const
  {
    // only a hole in GTK's surface exposes the synchronized layer
    // beneath it
    g_autoptr (GdkPaintable) scene = gtk_widget_paintable_new (canvas);
    auto *snapshot = gtk_snapshot_new ();
    gdk_paintable_snapshot (scene, GDK_SNAPSHOT (snapshot),
                            gtk_widget_get_width (canvas),
                            gtk_widget_get_height (canvas));
    g_autoptr (GskRenderNode) node = gtk_snapshot_free_to_node (snapshot);
    auto *image = node;
    if (image && gsk_render_node_get_node_type (image) == GSK_CLIP_NODE)
      image = gsk_clip_node_get_child (image);
    return image && gsk_render_node_get_node_type (image) == GSK_COMPOSITE_NODE
           && gsk_composite_node_get_operator (image)
                  == GSK_PORTER_DUFF_DEST_OUT_SOURCE;
  }

  std::array<int, 2>
  device (point_in<space::shown> sample) const
  {
    const auto p = canvas_mapping (canvas)->forward (sample);
    return { int (p.x * scale), int (p.y * scale) };
  }
};

static void
_wait_presented (std::initializer_list<const view *> windows,
                 bool layer = true,
                 std::source_location site = std::source_location::current ())
{
  // the clock can advance to a skipped frame before feedback arrives
  using timing
      = std::unique_ptr<GdkFrameTimings, decltype (&gdk_frame_timings_unref)>;
  std::vector<std::vector<timing>> frames (windows.size ());
  gtk::connections links;
  for (const auto *v : windows)
    links.push_back (gtk::connect (
        gtk_widget_get_frame_clock (v->canvas), "after-paint",
        [v, layer, &pending = frames[links.size ()]] (GdkFrameClock *clock)
          {
            if (!layer || v->managed ())
              {
                auto *frame = gdk_frame_clock_get_current_timings (clock);
                pending.push_back ({ gdk_frame_timings_ref (frame),
                                     gdk_frame_timings_unref });
              }
          }));
  wait (
      [&]
        {
          return std::ranges::all_of (
              frames,
              [] (const auto &pending)
                {
                  return std::ranges::any_of (
                      pending, gdk_frame_timings_get_presentation_time,
                      &timing::get);
                });
        },
      site);
}

static bool
_near (std::array<int, 3> a, std::array<int, 3> b)
{
  for (int c = 0; c < 3; ++c)
    if (std::abs (a[c] - b[c]) > 2)
      {
        std::fprintf (stderr, "got %d %d %d, expected %d %d %d\n", a[0], a[1],
                      a[2], b[0], b[1], b[2]);
        return false;
      }
  return true;
}

// KWin's SDR monitors have Rec.709 primaries and a pure power of 2.2, where
// GTK's own encoding of the same light has the linear toe of sRGB
static int
_code (double light)
{
  return int (std::lround (255 * std::pow (std::min (light, 1.), 1 / 2.2)));
}

// ITU-R BT.2087: Rec.709 light in Rec.2020 primaries
static rgb
_wide (float r, float g, float b)
{
  return { .6274f * r + .3293f * g + .0433f * b,
           .0691f * r + .9195f * g + .0114f * b,
           .0164f * r + .0880f * g + .8956f * b };
}

int
main ()
{
  gtk_init ();
  for (auto [peak, settled] : { std::pair{ .5, 1. },
                                { 1., 1. },
                                { 1.08, 1. },
                                { std::exp2 (.125), std::exp2 (.125) },
                                { 4.3, 4. },
                                { 1000. / 203, std::exp2 (2.25) } })
    check (std::abs (settled_headroom (peak) - settled) < 1e-9);
  const pinned_source source (std::array<std::uint8_t, 1>{ 7 });
  revision_resources resources;
  resources.originals.emplace (source.id (), source);
  edit image{};
  image.source = source.id ();
  image.working = DT_COLORSPACE_LIN_REC2020;
  image.output = { DT_COLORSPACE_LIN_REC2020, "",
                   DT_INTENT_RELATIVE_COLORIMETRIC, 0, 1000 };
  const auto request = capture_request (cases::valid (image), resources,
                                        render_options{ { 0, 0, 64, 64 } });

  view plain (1, "Virtual-0", 1), dense (2, "Virtual-1", 1.5);
  for (auto *v : { &plain, &dense })
    {
      const auto &out = v->display->output ();
      wait ([&] { return out.gamut.has_value (); });
      constexpr display_gamut rec709{
        .64, .33, .30, .60, .15, .06, .3127, .329
      };
      for (std::size_t i = 0; i < rec709.size (); ++i)
        check (std::abs (out.gamut->at (i) - rec709[i]) < .001);
      check (out.compositor_managed
             && out.image.settings.type == DT_COLORSPACE_LIN_REC2020
             && out.image.settings.peak == 203
             && out.device.settings.type == DT_COLORSPACE_LIN_REC709);
      const auto before = out;
      v->display->prefer (bind_target (
          { DT_COLORSPACE_FILE, "", DT_INTENT_RELATIVE_COLORIMETRIC, 0, 203 },
          builtin_icc (DT_COLORSPACE_SRGB)));
      check (out == before);
    }

  // dark gray, a saturated Rec.709 color, white, and light above the peak
  const std::array<rgb, 4> light{ _wide (.01f, .01f, .01f),
                                  _wide (.5f, .2f, .02f), _wide (1, 1, 1),
                                  _wide (4, 4, 4) };
  const std::array<std::array<int, 3>, 4> codes{
    { { _code (.01), _code (.01), _code (.01) },
      { _code (.5), _code (.2), _code (.02) },
      { 255, 255, 255 },
      { 255, 255, 255 } }
  };
  const auto quadrants
      = [&] (int x, int y) { return light[(x >= 32) + 2 * (y >= 32)]; };
  const auto verify
      = [&] (const view &v, const std::array<std::array<int, 3>, 4> &expected)
    {
      const cases::screenshot shot (v.connector);
      check (shot.width == 1024 && shot.height == 768);
      for (int i = 0; i < 4; ++i)
        {
          const auto [x, y]
              = v.device ({ i % 2 ? 48. : 16., i / 2 ? 48. : 16. });
          if (!_near (shot.at (x, y), expected[i]))
            return false;
        }
      return true;
    };
  for (auto *v : { &plain, &dense })
    v->show (request, 64, 64, quadrants);
  _wait_presented ({ &plain, &dense });
  check (verify (plain, codes));
  check (verify (dense, codes));

  // GTK draws above the image, and nothing of the image leaks around it
  auto marks = claim_canvas (
      dense.canvas,
      { .overlay = [] (GtkSnapshot *snapshot, const canvas_frame &frame)
          {
            const GdkRGBA blue{ 0, 0, 1, 1 };
            const auto p = frame.map.forward ({ 16, 16 });
            graphene_rect_t area;
            graphene_rect_init (&area, p.x - 10, p.y - 10, 20, 20);
            gtk_snapshot_append_color (snapshot, &blue, &area);
          } });
  _wait_presented ({ &dense }, false);
  auto marked = codes;
  marked[0] = { 0, 0, 255 };
  check (verify (dense, marked) && verify (plain, codes));
  const auto beside = cases::screenshot ("Virtual-1").at (20, 400);
  check (beside[0] > 200
         && beside == cases::screenshot ("Virtual-1").at (1000, 400));
  marks.reset ();

  // the same geometry with other pixels, then the same pixels moved
  dense.show (request, 64, 64, [&] (int x, int y)
                { return light[3 - (x >= 32) - 2 * (y >= 32)]; });
  _wait_presented ({ &dense });
  check (verify (dense, { codes[3], codes[2], codes[1], codes[0] }));
  pan_canvas (dense.canvas, 37, -21);
  zoom_canvas (dense.canvas, { 300, 250 }, .7);
  _wait_presented ({ &dense });
  check (verify (dense, { codes[3], codes[2], codes[1], codes[0] }));

  // reference white stays where it was when the frame has two stops above it
  dense.show (request, 64, 64, quadrants, 812);
  _wait_presented ({ &dense });
  check (verify (dense, codes));

  // one image pixel on one device pixel, at any whole device position
  dense.show (request, 1400, 1200, [] (int x, int y)
                { return (x + y) % 2 ? rgb{ 1, 1, 1 } : rgb{ 0, 0, 0 }; });
  fit_canvas (dense.canvas);
  set_magnification (dense.canvas, { zoom_mode::fixed, 1. });
  check (std::abs (canvas_mapping (dense.canvas)->scale * dense.scale - 1.)
         < 1e-9);
  for (int device : { 31, 32, 40 })
    {
      const auto map = canvas_mapping (dense.canvas).value ();
      pan_canvas (dense.canvas, -device / 1.5 - map.origin.x,
                  -30 / 1.5 - map.origin.y);
      _wait_presented ({ &dense });
      const cases::screenshot shot ("Virtual-1");
      for (int y = 0; y < 40; ++y)
        for (int x = 0; x < 40; ++x)
          {
            const int code = (x + y + device) % 2 ? 255 : 0;
            check (_near (shot.at (x, y), { code, code, code }));
          }
    }

  // a new session shows nothing of the old one
  bind_canvas (plain.canvas,
               std::make_shared<render_view> (session_id{ 2 }, view_id{ 1 }));
  _wait_presented ({ &plain }, false);
  check (cases::screenshot ("Virtual-0").at (512, 384) == beside);
  for (auto *v : { &plain, &dense })
    {
      v->display.reset ();
      gtk_window_destroy (v->window);
    }
  cases::pause (100);
}
