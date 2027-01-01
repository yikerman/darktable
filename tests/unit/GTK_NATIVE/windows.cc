/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/input.h"
#include "screen.h"
#include "tests/unit/DESK/desktop.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/workspace.hpp"

#include <X11/Xatom.h>
#include <X11/extensions/Xrandr.h>
#include <cstring>
#include <gdk/x11/gdkx.h>
#include <lcms2.h>

#include <cmath>
#include <cstdio>
#include <semaphore>
#include <string_view>

using namespace dt;
using cases::check, cases::wait;

using handle = std::unique_ptr<void, decltype (&cmsCloseProfile)>;
using bytes = std::vector<std::uint8_t>;

static handle
_rgb (cmsCIExyYTRIPLE primaries, double gamma)
{
  const cmsCIExyY white{ .3127, .3290, 1 };
  const std::unique_ptr<cmsToneCurve, decltype (&cmsFreeToneCurve)> curve (
      cmsBuildGamma (nullptr, gamma), cmsFreeToneCurve);
  cmsToneCurve *curves[]{ curve.get (), curve.get (), curve.get () };
  return { cmsCreateRGBProfile (&white, &primaries, curves), cmsCloseProfile };
}

static bytes
_icc (const handle &profile)
{
  cmsUInt32Number size = 0;
  cmsSaveProfileToMem (profile.get (), nullptr, &size);
  bytes result (size);
  check (cmsSaveProfileToMem (profile.get (), result.data (), &size));
  return result;
}

// another X11 client, as the color daemon of a session is
struct color_daemon
{
  Display *x = XOpenDisplay (nullptr);

  void
  publish (const char *connector, const bytes &profile)
  {
    int count = 0;
    auto *monitors = XRRGetMonitors (x, DefaultRootWindow (x), True, &count);
    int index = -1;
    for (int i = 0; i < count; ++i)
      {
        char *name = XGetAtomName (x, monitors[i].name);
        if (!std::string_view (name).compare (connector))
          index = i;
        XFree (name);
      }
    XRRFreeMonitors (monitors);
    check (index >= 0);
    const auto name = index ? "_ICC_PROFILE_" + std::to_string (index)
                            : std::string ("_ICC_PROFILE");
    XChangeProperty (x, DefaultRootWindow (x),
                     XInternAtom (x, name.c_str (), False), XA_CARDINAL, 8,
                     PropModeReplace, profile.data (), profile.size ());
    XSync (x, False);
  }
};

// a frame can meet a resize by the X server. GDK then makes a new swapchain
// and draws again, but warns, which ends a test that runs with fatal warnings
static GLogWriterOutput
_write (GLogLevelFlags level, const GLogField *fields, gsize count,
        gpointer data)
{
  for (gsize i = 0; i < count; ++i)
    if (!std::strcmp (fields[i].key, "MESSAGE")
        && std::strstr (static_cast<const char *> (fields[i].value),
                        "VK_ERROR_OUT_OF_DATE_KHR"))
      return G_LOG_WRITER_HANDLED;
  return g_log_writer_default (level, fields, count, data);
}

static void
_place (GtkWindow *window, const char *connector)
{
  auto *monitor = cases::monitor (connector);
  gtk_window_fullscreen_on_monitor (window, monitor);
  wait (
      [&]
        {
          auto *surface = gtk_native_get_surface (GTK_NATIVE (window));
          return gtk_window_is_fullscreen (window)
                 && gdk_display_get_monitor_at_surface (
                        gdk_display_get_default (), surface)
                        == monitor;
        });
}

int
main ()
{
  g_log_set_writer_func (_write, nullptr, nullptr);
  cases::profile paths;
  auto *app = gtk_application_new ("org.darktable.test.native",
                                   G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  const bool x11 = GDK_IS_X11_DISPLAY (gdk_display_get_default ());

  // the panels disagree about which channel is which
  const cmsCIExyY r{ .64, .33, 1 }, g{ .30, .60, 1 }, b{ .15, .06, 1 };
  const auto light = _rgb ({ r, g, b }, 1), rotated = _rgb ({ g, b, r }, 1.8),
             steep = _rgb ({ r, g, b }, 2.6);
  const auto left = _icc (rotated), right = _icc (steep);
  std::optional<color_daemon> daemon;
  if (x11)
    {
      daemon.emplace ();
      daemon->publish ("Virtual-0", left);
      daemon->publish ("Virtual-1", right);
    }

  work_queue queue{ 2 };
  edit_events events;
  catalog_store store (paths.database);
  const auto file = paths.output / "chart.tif";
  cases::write_chart (file);
  const auto version = import_source (store, events, file);
  auto *host = open_window (app, "dt-editor");
  gtk_window_set_decorated (host, false);
  {
    darkroom room (app, store, events, queue, host);
    const auto settle = [&]
      {
        wait ([&] { return !room.busy (); });
        if (!room.error ().empty ())
          g_error ("render failed %s", room.error ().c_str ());
      };
    const auto shown
        = [&] (bool proof) { return room.view (proof)->accepted (); };
    // the monitor a frame was made for
    const auto made_for = [&] (bool proof, const bytes &profile)
      {
        const auto frame = shown (proof);
        if (!frame)
          return false;
        const auto &display = *frame->frame->display;
        const auto &target = display.monitor;
        if (!x11)
          return target.settings.type == DT_COLORSPACE_LIN_REC2020
                 && target.settings.peak == 203
                 && display.window_profile ().settings.type
                        == DT_COLORSPACE_SRGB;
        return target.profile && display.window_profile () == target
               && target.profile->id () == pinned_asset (profile).id ();
      };
    const auto place = [&] (bool proof, const char *connector)
      { _place (room.window (proof), connector); };
    check (room.open (version));
    settle ();
    const auto srgb = bind_target (
        { DT_COLORSPACE_SRGB, "", DT_INTENT_RELATIVE_COLORIMETRIC, 0, 203 });
    room.set_proof (srgb);
    room.toggle_second ();
    place (false, "Virtual-0");
    place (true, "Virtual-1");
    wait (
        [&]
          {
            return !room.busy () && made_for (false, left)
                   && made_for (true, right);
          });
    check (shown (true)->frame->display->proof == srgb
           && shown (false)->frame->display->proof == srgb);

    const auto source = decode_source (
        *room.current ()->document.resources.originals.begin ()->second,
        decode_quality::full,
        room.current ()->document.editor.current ()->working);
    const auto exported = [&]
      {
        const auto &doc = room.current ()->document;
        const auto root = doc.editor.current ();
        render_options options{ photo_bounds (*root, source) };
        options.purpose = render_purpose::export_file;
        const auto request = capture_request (root, doc.resources, options);
        return encode_frame (make_frame (
            *request, render_dispatch ().render (request, source, {})));
      };
    const auto before = exported ();
    const auto same_export = [&]
      {
        const auto now = exported ();
        const auto area = now.bounds ();
        if (area != before.bounds ())
          return false;
        for (int y = area.y; y < area.y + area.height; ++y)
          for (int x = area.x; x < area.x + area.width; ++x)
            for (int c = 0; c < 3; ++c)
              if (now (x, y, c) != before (x, y, c))
                return false;
        return true;
      };

    // light of an opaque pixel of the chart, on a screen as its panel needs
    // it. only the panels of the X11 clients are not what KWin takes them for
    const auto arrives
        = [&] (bool proof, const char *connector, const handle &panel)
      {
        constexpr point_in<space::shown> sample{ 1, 2 };
        const auto expected = cases::chart[2 * cases::chart_region.width + 1];
        std::array<std::uint8_t, 3> code{};
        const auto fallback = _rgb ({ r, g, b }, 2.2);
        const std::unique_ptr<void, decltype (&cmsDeleteTransform)> transform (
            cmsCreateTransform (
                light.get (), TYPE_RGB_FLT, (x11 ? panel : fallback).get (),
                TYPE_RGB_8, INTENT_RELATIVE_COLORIMETRIC, cmsFLAGS_NOCACHE),
            cmsDeleteTransform);
        cmsDoTransform (transform.get (), expected.data (), code.data (), 1);
        cases::pause (700);
        const auto p = canvas_mapping (room.canvas (proof))->forward (sample);
        graphene_point_t corner;
        const graphene_point_t at (p.x, p.y);
        check (gtk_widget_compute_point (room.canvas (proof),
                                         GTK_WIDGET (room.window (proof)), &at,
                                         &corner));
        const cases::screenshot shot (connector);
        const double scale = shot.width
                             / double (gtk_widget_get_width (
                                 GTK_WIDGET (room.window (proof))));
        const auto got
            = shot.at (int (corner.x * scale), int (corner.y * scale));
        // the nearest device pixel sees a trace of the next sample
        const auto linear = [] (int v) { return std::pow (v / 255., 2.2); };
        for (int c = 0; c < 3; ++c)
          if (std::abs (linear (got[c]) - linear (code[c])) > .005)
            {
              std::fprintf (stderr, "%s got %d %d %d, expected %d %d %d\n",
                            connector, got[0], got[1], got[2], code[0],
                            code[1], code[2]);
              return false;
            }
        return true;
      };
    check (arrives (false, "Virtual-0", rotated));
    check (arrives (true, "Virtual-1", steep));

    if (x11)
      {
        // a new profile reaches the window on its monitor only
        const auto untouched = shown (true);
        daemon->publish ("Virtual-0", right);
        wait ([&] { return !room.busy () && made_for (false, right); });
        check (shown (true) == untouched
               && arrives (false, "Virtual-0", steep));
        // a broken one counts as none
        daemon->publish ("Virtual-0", { 1, 2, 3 });
        wait (
            [&]
              {
                return !room.busy ()
                       && shown (false)->frame->display->monitor.settings.type
                              == DT_COLORSPACE_LIN_REC709;
              });
        const auto wide
            = bind_target ({ DT_COLORSPACE_LIN_REC2020, "",
                             DT_INTENT_RELATIVE_COLORIMETRIC, 0, 203 });
        room.set_monitor (wide);
        settle ();
        check (shown (false)->frame->display->window_profile () == wide);
        daemon->publish ("Virtual-0", left);
        wait ([&] { return !room.busy () && made_for (false, left); });
      }

    // unplug the monitor of the proof while a render for it runs
    auto slow = room.view (true);
    const auto old = shown (true);
    auto started = std::make_shared<std::binary_semaphore> (0),
         release = std::make_shared<std::binary_semaphore> (0);
    const auto ticket = slow->request (old->request);
    // the darkroom knows nothing of the end of a render that it did not start
    gtk::wakeup stale (
        [&]
          {
            if (x11)
              room.observe ({}, true);
          });
    slow->poll (
        queue,
        [started, release, old] (request_ptr, std::stop_token)
          {
            started->release ();
            if (!release->try_acquire_for (std::chrono::seconds (8)))
              throw std::runtime_error ("timed out");
            return old->frame;
          },
        stale.remote ());
    check (started->try_acquire_for (std::chrono::seconds (2)));
    cases::run ("kscreen-doctor output.Virtual-1.disable");
    wait ([&] { return !cases::monitor ("Virtual-1"); });
    // the frame for another panel is void. a frame the compositor converts is
    // not
    if (x11)
      wait ([&] { return !slow->current (ticket); });
    release->release ();
    if (!x11)
      {
        wait ([&] { return slow->poll (queue, {}); });
        check (slow->accepted ()->id == ticket
               && present_canvas (room.canvas (true)));
      }
    wait ([&] { return !room.busy () && made_for (true, left); });
    settle ();
    check (shown (true)->frame->display->proof == srgb && same_export ());
    check (arrives (true, "Virtual-0", rotated));

    // plug it back in as the primary monitor, which renumbers the other one
    cases::run (
        "kscreen-doctor output.Virtual-1.enable output.Virtual-1.scale.1.5");
    wait ([&] { return cases::monitor ("Virtual-1") != nullptr; });
    cases::run ("kscreen-doctor output.Virtual-1.priority.1");
    cases::pause (500);
    if (x11)
      {
        daemon->publish ("Virtual-0", left);
        daemon->publish ("Virtual-1", right);
      }
    place (true, "Virtual-1");
    wait (
        [&]
          {
            return !room.busy () && made_for (true, right)
                   && made_for (false, left);
          });
    check (arrives (true, "Virtual-1", steep)
           && arrives (false, "Virtual-0", rotated) && same_export ());
  }
  gtk_window_destroy (host);

  // thumbnails have the pixels of their monitor, and its profile
  const auto photo = paths.output / "photo.tif";
  {
    const auto tiff = cases::create_tiff (photo);
    TIFFSetField (tiff.get (), TIFFTAG_IMAGEWIDTH, 600);
    TIFFSetField (tiff.get (), TIFFTAG_IMAGELENGTH, 400);
    TIFFSetField (tiff.get (), TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB);
    TIFFSetField (tiff.get (), TIFFTAG_BITSPERSAMPLE, 8);
    TIFFSetField (tiff.get (), TIFFTAG_SAMPLESPERPIXEL, 3);
    TIFFSetField (tiff.get (), TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
    bytes row (1800, 128);
    for (int y = 0; y < 400; ++y)
      check (TIFFWriteScanline (tiff.get (), row.data (), y) >= 0);
  }
  const auto id = import_source (store, events, photo);
  {
    cases::desktop library (app, paths.database);
    const auto paintable = [&] () -> GdkPaintable *
      {
        auto *picture = library.table ()->picture (id);
        return picture ? gtk_picture_get_paintable (picture) : nullptr;
      };
    wait ([&] { return !library.busy () && paintable (); });
    _place (library.window (), "Virtual-1");
    const double scale = x11 ? 1 : 1.5;
    const auto density = [&]
      {
        auto *p = paintable ();
        if (!p || library.busy ())
          return 0.;
        // a denser texture is wrapped at its logical size
        return GDK_IS_TEXTURE (p) ? 1. : 1.5;
      };
    wait ([&] { return density () == scale; });
    // round the source to device pixels before returning to logical units
    const auto edge = gtk_widget_get_width (library.table ()->widget ()) / 5;
    check (edge > 0 && library.table ()->edge () == edge);
    check (std::abs (gdk_paintable_get_intrinsic_width (paintable ()) - edge)
               <= 1
           && std::abs (gdk_paintable_get_intrinsic_height (paintable ())
                        - 2. * edge / 3)
                  <= 1);
    if (x11)
      {
        g_autoptr (GdkPaintable) stale
            = GDK_PAINTABLE (g_object_ref (paintable ()));
        daemon->publish ("Virtual-1", left);
        wait (
            [&]
              {
                return !library.busy () && paintable ()
                       && paintable () != stale;
              });
      }
  }
  g_object_unref (app);
}
