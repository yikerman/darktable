/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/bound_target.h"

#include <array>
#include <functional>
#include <gtk/gtk.h>
#include <lcms2.h>
#include <memory>
#include <optional>
#include <utility>

namespace dt
{
// CIE 1931 xy pairs for red, green, blue and white
using display_gamut = std::array<double, 8>;

struct display_output
{
  bound_target image;  // what a canvas shows its frames in
  bound_target device; // what everything else GTK draws reaches the monitor in
  double scale = 1;    // device pixels per logical pixel, a multiple of 1/120

  bool compositor_managed = false;
  std::optional<display_gamut> gamut{};

  display_targets
  targets (std::optional<bound_target> proof = {}, bool paper = false) const
  {
    // an untagged window uses sRGB independently of the image surface
    // (gui/presenter_wayland.c:512-520)
    return { image, std::move (proof), paper,
             compositor_managed ? window_encoding::srgb
                                : window_encoding::monitor };
  }

  bool operator== (const display_output &) const = default;
};

// Bauhaus ramps use the monitor matrix and its per-channel TRCs. LUT
// monitors use sRGB for controls only (common/iop_profile.c in 568e41788a)
struct slider_profile
{
  slider_profile () = default;
  explicit slider_profile (const bound_target &device);
  std::array<float, 9> from_srgb{ 1, 0, 0, 0, 1, 0, 0, 0, 1 };
  GdkRGBA encode (double r, double g, double b) const;

private:
  std::array<std::shared_ptr<cmsToneCurve>, 3> curves{};
};

// headroom the canvases are rendered for, in steps of 1/8 EV rounded down
double settled_headroom (double peak);

enum class display_profile_source
{
  all,
  xatom,
  colord
};

// follows the monitor a window is on. a compositor that converts tagged
// surfaces takes the image in linear Rec.2020 up to the headroom, and no
// monitor profile applies here. otherwise both outputs are the ICC file the
// user chose, the monitor profile, or the preference.
class window_display
{
public:
  using listener = std::function<void (const display_output &previous)>;

  // owner thread only. changed runs from the main loop or from prefer()
  window_display (GtkWindow *window, bound_target preference, listener changed,
                  display_profile_source source = display_profile_source::all);
  ~window_display ();
  window_display (const window_display &) = delete;

  const display_output &output () const;
  void prefer (bound_target preference,
               display_profile_source source = display_profile_source::all);

private:
  struct state;
  std::unique_ptr<state> data;
};
}
