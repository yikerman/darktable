/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/display.hpp"
#include "codecs/icc.h"
#include "codecs/output_tags.h"
#include "runtime/point.h"
#include "ui/gtk_ffi.hpp"
#include "ui/platform/display.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace dt
{
slider_profile::slider_profile (const bound_target &device)
{
  // the compositor takes the whole GTK interface in sRGB
  if (!device.profile
      && (device.linear_rgb || device.settings.type == DT_COLORSPACE_SRGB))
    return;
  const auto primaries = delivery_primaries (device);
  const auto bytes = output_icc (device);
  if (!primaries || !bytes)
    return;
  const auto icc = icc::open (*bytes);
  decltype (curves) inverse;
  std::size_t c = 0;
  for (auto tag : { cmsSigRedTRCTag, cmsSigGreenTRCTag, cmsSigBlueTRCTag })
    {
      const auto *curve
          = static_cast<const cmsToneCurve *> (cmsReadTag (icc.get (), tag));
      if (!curve)
        return;
      auto &trc = inverse[c++];
      trc.reset (cmsReverseToneCurve (curve), cmsFreeToneCurve);
      if (!trc)
        return;
    }
  curves = std::move (inverse);
  from_srgb = matrix_between (working_profile (DT_COLORSPACE_LIN_REC709),
                              *primaries);
}

GdkRGBA
slider_profile::encode (double r, double g, double b) const
{
  const auto code = [this] (int c, double value)
    {
      if (curves[c])
        return cmsEvalToneCurveFloat (curves[c].get (), value);
      return float (value <= .0031308
                        ? 12.92 * value
                        : 1.055 * std::pow (value, 1. / 2.4) - .055);
    };
  return { code (0, r), code (1, g), code (2, b), 1 };
}

double
settled_headroom (double peak)
{
  // the margin keeps an exact step from losing itself to rounding
  return std::exp2 (std::floor (std::log2 (std::max (peak, 1.)) * 8 + 1e-4)
                    / 8);
}

struct window_display::state
{
  GtkWindow *window;
  bound_target preference;
  display_profile_source source;
  listener changed{};
  display_output current;
  GdkSurface *surface = nullptr;
  platform::observer observe{};
  platform::observation output{};
  double settled = 1;
  gtk::source timer{};
  gtk::connections links{}, surface_links{};

  state (GtkWindow *w, bound_target p, listener l, display_profile_source from)
      : window (w), preference (std::move (p)), source (from),
        current{ preference, preference }
  {
    links.push_back (gtk::connect (window, "map", [this] { attach (); }));
    links.push_back (gtk::connect (window, "unmap", [this] { detach (); }));
    if (gtk_widget_get_mapped (GTK_WIDGET (window)))
      attach ();
    changed = std::move (l);
  }

  void
  attach ()
  {
    surface = gtk_native_get_surface (GTK_NATIVE (window));
    const auto refresh = [this]
      {
        if (observe)
          observe (source);
      };
    auto *monitors
        = gdk_display_get_monitors (gdk_surface_get_display (surface));
    surface_links.push_back (
        gtk::connect (monitors, "items-changed", refresh));
    for (const char *signal : { "enter-monitor", "leave-monitor" })
      surface_links.push_back (gtk::connect (surface, signal, refresh));
    surface_links.push_back (
        gtk::connect (surface, "notify::scale", [this] { update (); }));
    observe = platform::observe (surface, [this] (platform::observation next)
                                   { report (std::move (next)); });
    refresh ();
    update ();
  }

  void
  detach ()
  {
    timer = {};
    observe = {};
    output = {};
    settled = 1;
    surface_links.clear ();
    surface = nullptr;
  }

  void
  report (platform::observation next)
  {
    if (const auto *screen = std::get_if<platform::managed> (&next))
      {
        const auto *last = std::get_if<platform::managed> (&output);
        const auto peak = settled_headroom (screen->headroom);
        if (!last || screen->gamut != last->gamut)
          {
            timer = {};
            settled = peak;
          }
        // compositors describe every step of a brightness animation, and
        // each change renders the photograph again
        else if (!timer && peak != settled)
          timer = gtk::after (
              1000,
              [this]
                {
                  settled = settled_headroom (
                      std::get<platform::managed> (output).headroom);
                  update ();
                });
      }
    else
      timer = {};
    output = std::move (next);
    update ();
  }

  display_output
  resolve () const
  {
    const double scale
        = surface ? gdk_surface_get_scale (surface) : current.scale;
    if (const auto *screen = std::get_if<platform::managed> (&output))
      {
        auto image = bind_target (
            { DT_COLORSPACE_LIN_REC2020, "", DT_INTENT_RELATIVE_COLORIMETRIC,
              0, float (settled * DT_HDR_REFERENCE_WHITE_NITS) });
        auto device = bind_target ({ DT_COLORSPACE_LIN_REC709, "",
                                     DT_INTENT_RELATIVE_COLORIMETRIC, 0,
                                     DT_HDR_REFERENCE_WHITE_NITS });
        return { std::move (image), std::move (device), scale, true,
                 screen->gamut };
      }
    const auto &published = std::get<platform::monitor_icc> (output);
    const auto &target
        = published && !preference.profile ? *published : preference;
    return { target, target, scale };
  }

  void
  update ()
  {
    auto next = resolve ();
    if (next == current)
      return;
    const auto previous = std::exchange (current, std::move (next));
    if (changed)
      changed (previous);
  }
};

window_display::window_display (GtkWindow *window, bound_target preference,
                                listener changed,
                                display_profile_source source)
    : data (std::make_unique<state> (window, std::move (preference),
                                     std::move (changed), source))
{
}

window_display::~window_display () = default;

const display_output &
window_display::output () const
{
  return data->current;
}

void
window_display::prefer (bound_target preference, display_profile_source source)
{
  data->preference = std::move (preference);
  if (std::exchange (data->source, source) != source && data->observe)
    data->observe (source);
  data->update ();
}
}
