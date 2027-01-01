/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/input.h"
#include "ops/contrastntexture/settings.h"
#include "ops/exposure/settings.h"
#include "ops/toneequal/settings.h"
#include "runtime/frame_output.h"
#include "screen.h"
#include "tests/unit/OPERATION_READINGS/chart.h"
#include "tests/unit/support/edits.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/display.hpp"
#include "ui/gui/presenter.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <future>
#include <memory>
#include <semaphore>
#include <source_location>
#include <thread>
#include <vector>

using namespace dt;
using cases::check, cases::wait;

using rgb = std::array<float, 3>;

namespace
{
const auto owner = std::this_thread::get_id ();
std::atomic<int> files{}, sampled{}, encoded{}, opaque{}, packed{};
std::atomic<bool> hold_next{}, hold_packed{}, fail_next_file{};
std::binary_semaphore entered (0), resume (0);

void
_worker (const char *operation, std::atomic<int> &calls)
{
  ++calls;
  if (std::this_thread::get_id () == owner)
    g_error ("GTK thread called %s", operation);
}

void
_hold (std::atomic<bool> &gate)
{
  if (gate.exchange (false))
    {
      entered.release ();
      if (!resume.try_acquire_for (std::chrono::seconds (5)))
        g_error ("blocked in a kernel before GTK could finish the frame");
    }
}
}

extern "C" int __real_memfd_create (const char *, unsigned);
extern "C" int
__wrap_memfd_create (const char *name, unsigned flags)
{
  _worker ("memfd_create", files);
  if (fail_next_file.exchange (false))
    {
      errno = ENOMEM;
      return -1;
    }
  return __real_memfd_create (name, flags);
}

extern "C" int __real_dt_hl_resample_cpu (halide_buffer_t *, int, int, float,
                                          float, float, int, int, int,
                                          halide_buffer_t *);
extern "C" int
__wrap_dt_hl_resample_cpu (halide_buffer_t *in, int sx, int sy, float x,
                           float y, float scale, int width, int lanczos,
                           int pitch, halide_buffer_t *out)
{
  _worker ("resample", sampled);
  _hold (hold_next);
  return __real_dt_hl_resample_cpu (in, sx, sy, x, y, scale, width, lanczos,
                                    pitch, out);
}

extern "C" int __real_dt_hl_frame_rgb_cpu (halide_buffer_t *, float, float,
                                           float, float, float, float, float,
                                           float, float, float, int,
                                           halide_buffer_t *);
extern "C" int
__wrap_dt_hl_frame_rgb_cpu (halide_buffer_t *in, float a, float b, float c,
                            float d, float e, float f, float g, float h,
                            float i, float peak, int srgb,
                            halide_buffer_t *out)
{
  _worker ("frame_rgb", encoded);
  return __real_dt_hl_frame_rgb_cpu (in, a, b, c, d, e, f, g, h, i, peak, srgb,
                                     out);
}

extern "C" int __real_dt_hl_print_paper_cpu (halide_buffer_t *, int,
                                             halide_buffer_t *);
extern "C" int
__wrap_dt_hl_print_paper_cpu (halide_buffer_t *in, int composite,
                              halide_buffer_t *out)
{
  _worker ("opaque alpha", opaque);
  return __real_dt_hl_print_paper_cpu (in, composite, out);
}

extern "C" int __real_dt_hl_layer_f16_cpu (halide_buffer_t *, int,
                                           halide_buffer_t *);
extern "C" int
__wrap_dt_hl_layer_f16_cpu (halide_buffer_t *in, int associate,
                            halide_buffer_t *out)
{
  _worker ("layer_f16", packed);
  const int status = __real_dt_hl_layer_f16_cpu (in, associate, out);
  check (!status);
  std::uint16_t alpha;
  std::memcpy (&alpha, out->host + 3 * sizeof (alpha), sizeof (alpha));
  check (alpha == 0x3c00);
  _hold (hold_packed);
  return status;
}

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
  present (const request_ptr &request, render_frame frame)
  {
    check (receiver->accept (
        receiver->request (request),
        std::make_shared<const render_frame> (std::move (frame))));
    check (present_canvas (canvas));
  }

  void
  show (const request_ptr &request, int width, int height, auto color,
        float peak = 203,
        dt_colorspaces_color_profile_type_t encoding
        = DT_COLORSPACE_LIN_REC2020)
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
    pixels (0, 0, 3) = .25f;
    const auto target = bind_target (
        { encoding, "", DT_INTENT_RELATIVE_COLORIMETRIC, 0, peak });
    present (request, { pixels, request->delivery, display_targets{ target },
                        encoding });
  }

  bool
  managed (GdkColorState *fallback = nullptr) const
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
    if (fallback)
      {
        check (image
               && gsk_render_node_get_node_type (image) == GSK_TEXTURE_NODE);
        check (gdk_color_state_equal (
            gdk_texture_get_color_state (gsk_texture_node_get_texture (image)),
            fallback));
      }
    return image && gsk_render_node_get_node_type (image) == GSK_COMPOSITE_NODE
           && gsk_composite_node_get_operator (image)
                  == GSK_PORTER_DUFF_DEST_OUT_SOURCE;
  }

  std::array<int, 2>
  device (point_in<space::shown> sample) const
  {
    const auto p = canvas_mapping (canvas)->forward (sample);
    const graphene_point_t at (p.x, p.y);
    graphene_point_t where;
    check (
        gtk_widget_compute_point (canvas, GTK_WIDGET (window), &at, &where));
    return { int (where.x * scale), int (where.y * scale) };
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
  int pending_draws = 0;
  gtk::connections links;
  for (const auto *v : windows)
    links.push_back (gtk::connect (
        gtk_widget_get_frame_clock (v->canvas), "after-paint",
        [v, layer, &pending_draws,
         &pending = frames[links.size ()]] (GdkFrameClock *clock)
          {
            if (!layer || v->managed ())
              {
                auto *frame = gdk_frame_clock_get_current_timings (clock);
                pending.push_back ({ gdk_frame_timings_ref (frame),
                                     gdk_frame_timings_unref });
              }
            else
              ++pending_draws;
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
  if (layer)
    std::printf ("managed at line %u, %zu window(s), %d earlier unmanaged "
                 "after-paint events\n",
                 site.line (), windows.size (), pending_draws);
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

static float
_srgb (float light)
{
  return light <= .0031308f ? 12.92f * light
                            : 1.055f * std::pow (light, 1.f / 2.4f) - .055f;
}

// ITU-R BT.2087: Rec.709 light in Rec.2020 primaries
static rgb
_wide (float r, float g, float b)
{
  return { .6274f * r + .3293f * g + .0433f * b,
           .0691f * r + .9195f * g + .0114f * b,
           .0164f * r + .0880f * g + .8956f * b };
}

static void
_diagnostics (view &screen)
{
  using namespace dt::ops;
  const pinned_source source (std::array<std::uint8_t, 1>{ 3 });
  revision_resources resources;
  resources.originals.emplace (source.id (), source);
  const auto original = cases::tone_chart (source.id (), 1);
  constexpr instance_id id{ 1 };
  edit image{};
  image.source = source.id ();
  render_options options{ .region = original.rgb ().bounds (),
                          .through = id,
                          .display = screen.display->output ().targets () };
  const auto show
      = [&] (const char *name, operation_values settings,
             std::optional<operation_view> diagnostic, rgb expected)
    {
      image.stack = { { id, std::move (settings), true, options.plane } };
      options.view = std::move (diagnostic);
      const auto request
          = capture_request (cases::valid (image), resources, options);
      auto frame
          = std::async (std::launch::async,
                        [&]
                          {
                            return make_frame (
                                *request, evaluate_photo (request, original));
                          })
                .get ();
      const bool tones = options.view || options.show_mask;
      check (frame.monitor_codes.has_value () == tones);

      hold_next = true;
      screen.present (request, std::move (frame));
      _wait_presented ({ &screen }, false);
      wait ([] { return entered.try_acquire (); });
      g_autoptr (GdkColorState) fallback
          = tones ? gdk_color_state_get_srgb ()
                  : gdk_color_state_get_rec2100_linear ();
      check (!screen.managed (fallback));
      const auto [x, y] = screen.device ({ 16, 16 });
      const auto gtk = cases::screenshot (screen.connector).at (x, y);
      resume.release ();
      _wait_presented ({ &screen });
      const auto native = cases::screenshot (screen.connector).at (x, y);
      std::printf ("%s %s: GTK %d %d %d, native %d %d %d\n", screen.connector,
                   name, gtk[0], gtk[1], gtk[2], native[0], native[1],
                   native[2]);
      for (int c = 0; c < 3; ++c)
        {
          const auto light = std::pow ((expected[c] + .055) / 1.055, 2.4);
          check (std::abs (gtk[c] - std::lround (255 * expected[c])) <= 2);
          check (std::abs (native[c] - _code (light)) <= 2);
        }
    };
  const float gray = _srgb (cases::half_mask);
  const auto photo = [&]
    { show ("photo", contrastntexture_settings{}, {}, { gray, gray, gray }); };
  photo ();
  show ("contrast", contrastntexture_settings{},
        view_of<contrastntexture_settings> (id, contrastntexture_view{}),
        { .5f, .5f, .5f });
  show ("equalizer",
        toneequal_settings{ .method = toneequal_method::mean,
                            .details = toneequal_filter::none },
        view_of<toneequal_settings> (id, toneequal_view{ true }),
        { .5f, .5f, .5f });
  options.plane = mask_id{ 7 };
  image.masks.emplace (*options.plane, mask{ id, .25f });
  options.show_mask = true;
  // gamma.c:313-338 mixes the window codes with coverage before tinting
  const float base = .75f * _srgb (.7f * gray + .3f * .25f);
  show ("mask", exposure_settings{}, {}, { base + .25f, base + .25f, base });
  options.show_mask = false;
  options.plane.reset ();
  image.masks.clear ();
  photo ();
}

int
main ()
{
  gtk::owned<GtkApplication> app (gtk_application_new (
      "org.darktable.test.layer", G_APPLICATION_NON_UNIQUE));
  check (
      g_application_register (G_APPLICATION (app.get ()), nullptr, nullptr));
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
      _diagnostics (*v);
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

  check (plain.receiver->accepted ()->frame->pixels (0, 0, 3) == .25f);
  const int before_marks = sampled.load ();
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
  check (sampled == before_marks);

  // the same geometry with other pixels, then the same pixels moved
  hold_next = true;
  dense.show (request, 64, 64, [&] (int x, int y)
                { return light[3 - (x >= 32) - 2 * (y >= 32)]; });
  _wait_presented ({ &dense }, false);
  wait ([] { return entered.try_acquire (); });
  const auto [mark_x, mark_y] = dense.device ({ 16, 16 });
  check (cases::screenshot (dense.connector).at (mark_x, mark_y) == marked[0]);
  marks.reset ();
  _wait_presented ({ &dense }, false);
  g_autoptr (GdkColorState) wide = gdk_color_state_get_rec2100_linear ();
  check (!dense.managed (wide));
  check (plain.managed () && verify (plain, codes));
  const auto fallback = cases::screenshot ("Virtual-1");
  const auto srgb
      = [] (float v) { return int (std::lround (255 * _srgb (v))); };
  const std::array<std::array<int, 3>, 4> transient{
    { codes[3],
      codes[2],
      { srgb (.5), srgb (.2), srgb (.02) },
      { srgb (.01), srgb (.01), srgb (.01) } }
  };
  for (int i = 0; i < 4; ++i)
    {
      const auto [x, y]
          = dense.device ({ i % 2 ? 48. : 16., i / 2 ? 48. : 16. });
      const auto pixel = fallback.at (x, y);
      check (_near (pixel, transient[i]));
      std::printf ("fallback %d: %d %d %d\n", i, pixel[0], pixel[1], pixel[2]);
    }
  resume.release ();
  _wait_presented ({ &dense });
  check (verify (dense, { codes[3], codes[2], codes[1], codes[0] }));
  const auto [gray_x, gray_y] = dense.device ({ 48, 48 });
  const auto gray = cases::screenshot (dense.connector).at (gray_x, gray_y);
  std::printf ("managed 1%% gray: %d %d %d\n", gray[0], gray[1], gray[2]);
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

  // resize, then move a canvas without changing its own size
  const auto inset = [&] (int left, int right)
    {
      gtk_widget_set_margin_start (plain.canvas, left);
      gtk_widget_set_margin_end (plain.canvas, right);
      _wait_presented ({ &plain });
      check (gtk_widget_get_width (plain.canvas) == 1024 - left - right);
      check (verify (plain, codes));
      const cases::screenshot shot (plain.connector);
      check (shot.at (left - 1, 384) == beside
             && shot.at (1024 - right, 384) == beside);
    };
  inset (260, 60);
  inset (60, 260);

  // supersede an already encoded result with changing frames and placement
  const int before = sampled.load ();
  hold_packed = true;
  plain.show (
      request, 64, 64, [&] (int x, int y)
        { return light[3 - (x >= 32) - 2 * (y >= 32)]; }, 812);
  _wait_presented ({ &plain }, false);
  wait ([] { return entered.try_acquire (); });
  const std::weak_ptr obsolete (plain.receiver->accepted ()->frame);
  for (int i = 0; i < 4; ++i)
    {
      plain.show (request, 64, 64, quadrants, i % 2 ? 203 : 406);
      zoom_canvas (plain.canvas, { 350, 384 }, 1.05);
      pan_canvas (plain.canvas, 8, -2);
      _wait_presented ({ &plain }, false);
      check (!plain.managed (wide));
    }
  check (sampled == before + 1 && !obsolete.expired ());
  resume.release ();
  _wait_presented ({ &plain });
  check (obsolete.expired () && sampled == before + 2
         && verify (plain, codes));

  // the remapped canvas still has only one worker slot
  hold_next = true;
  plain.show (request, 64, 64, quadrants, 812);
  _wait_presented ({ &plain }, false);
  wait ([] { return entered.try_acquire (); });
  gtk_widget_set_visible (plain.canvas, false);
  check (!plain.receiver->accepted () && !canvas_mapping (plain.canvas));
  gtk_widget_set_visible (plain.canvas, true);
  fit_canvas (plain.canvas);
  constexpr std::array<rgb, 4> narrow{
    { { .01f, .01f, .01f }, { .5f, .2f, .02f }, { 1, 1, 1 }, { 4, 4, 4 } }
  };
  plain.show (
      request, 64, 64,
      [&] (int x, int y) { return narrow[(x >= 32) + 2 * (y >= 32)]; }, 406,
      DT_COLORSPACE_LIN_REC709);
  _wait_presented ({ &plain }, false);
  g_autoptr (GdkColorState) linear = gdk_color_state_get_srgb_linear ();
  check (!plain.managed (linear) && sampled == before + 3);
  resume.release ();
  _wait_presented ({ &plain });
  check (sampled == before + 4 && verify (plain, codes));

  // hide before dispatch, then let the main loop run past queued wakeups
  const int attempts = files.load ();
  plain.show (request, 64, 64, quadrants);
  const std::weak_ptr hidden (plain.receiver->accepted ()->frame);
  gtk_widget_set_visible (plain.canvas, false);
  check (hidden.expired ());
  bool idle = false;
  const auto passed = gtk::idle ([&] { idle = true; });
  wait ([&] { return idle; });
  check (!plain.receiver->accepted () && files == attempts);
  gtk_widget_set_visible (plain.canvas, true);

  // a failed frame stays on the current texture through repeated redraws
  {
    int faults = 0, draws = 0;
    gtk::fault_sink sink ([&] (const std::string &) { ++faults; });
    fail_next_file = true;
    plain.show (request, 64, 64, quadrants);
    _wait_presented ({ &plain }, false);
    wait ([&] { return faults == 1; });
    check (!plain.managed (wide));
    check (verify (
        plain, { transient[3], transient[2], transient[1], transient[0] }));
    canvas_overlay (plain.canvas,
                    [&] (GtkSnapshot *, const canvas_frame &) { ++draws; });
    for (int i = 0; i < 3; ++i)
      {
        const int previous = draws;
        gtk_widget_queue_draw (plain.canvas);
        wait ([&] { return draws > previous; });
        check (!plain.managed (wide));
      }
    canvas_overlay (plain.canvas, {});
    check (files == attempts + 1 && faults == 1);
    std::printf ("hidden starts=0, allocation attempts=1, faults=%d, texture "
                 "redraws=%d\n",
                 faults, draws);
  }
  plain.show (request, 64, 64, quadrants);
  _wait_presented ({ &plain });
  check (files == attempts + 2 && verify (plain, codes));

  // a new session shows nothing of the old one even if the worker finishes
  hold_next = true;
  plain.show (request, 64, 64, quadrants);
  _wait_presented ({ &plain }, false);
  wait ([] { return entered.try_acquire (); });
  const std::weak_ptr replaced (plain.receiver->accepted ()->frame);
  bind_canvas (plain.canvas,
               std::make_shared<render_view> (session_id{ 2 }, view_id{ 1 }));
  _wait_presented ({ &plain }, false);
  check (!canvas_mapping (plain.canvas) && !plain.receiver->accepted ());
  resume.release ();
  wait ([&] { return replaced.expired (); });
  check (cases::screenshot ("Virtual-0").at (512, 384) == beside);

  // the last application window can close inside the resampling call
  gtk_window_set_application (dense.window, app.get ());
  hold_next = true;
  dense.show (request, 64, 64, quadrants);
  _wait_presented ({ &dense }, false);
  wait ([] { return entered.try_acquire (); });
  const std::weak_ptr closing (dense.receiver->accepted ()->frame);
  const int before_close = encoded.load ();
  for (auto *v : { &plain, &dense })
    {
      v->display.reset ();
      gtk_window_destroy (v->window);
    }
  check (!dense.receiver->accepted () && !closing.expired ());
  gtk::source release;
  const auto activation
      = gtk::connect (app.get (), "activate", [&]
                        { release = gtk::idle ([] { resume.release (); }); });
  check (!g_application_run (G_APPLICATION (app.get ()), 0, nullptr));
  check (closing.expired () && encoded == before_close);
  std::printf ("worker calls file=%d resample=%d color=%d opaque=%d pack=%d\n",
               files.load (), sampled.load (), encoded.load (), opaque.load (),
               packed.load ());
  check (files && sampled && encoded && opaque && packed);
}
