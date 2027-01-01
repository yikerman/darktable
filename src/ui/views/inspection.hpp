/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/coords.hpp"
#include "ui/gui/settings.hpp"

#include <array>

namespace dt::inspection
{
inline const setting<std::string> info_pattern{
  "plugins/darkroom", "image_infos_pattern",
  N_ ("pattern for the image information line"),
  "$(EXIF.EXPOSURE) • f/$(EXIF.APERTURE) • $(EXIF.FOCAL.LENGTH) mm • ISO "
  "$(EXIF.ISO) $(GPS.LOCATION.ICON) $(EXIF.FLASH.ICON)"
};
inline const setting<int> info_position{
  "plugins/darkroom",
  "image_infos_position",
  N_ ("position of the image information line"),
  3,
  0,
  4,
  { { 0, N_ ("top left") },
    { 1, N_ ("top right") },
    { 2, N_ ("top center") },
    { 3, N_ ("bottom") },
    { 4, N_ ("hidden") } }
};
inline const setting<int> mode{
  "plugins/darkroom/histogram", "mode", N_ ("scopes"), 3, 2, 6
};
inline const setting<bool> gamut{ "darkroom/ui/overexposed", "enabled",
                                  N_ ("gamut warning") };
inline const setting<bool> sensor{ "darkroom/ui/rawoverexposed", "enabled",
                                   N_ ("raw overexposed") };
inline const setting<int> scheme{
  "darkroom/ui/overexposed", "colorscheme", N_ ("color scheme"), 1, 0, 2
};
inline const setting<int> raw_mode{
  "darkroom/ui/rawoverexposed", "mode", N_ ("mode"), 0, 0, 2
};
inline const setting<int> raw_scheme{
  "darkroom/ui/rawoverexposed", "colorscheme", N_ ("color scheme"), 0, 0, 3
};
inline const setting<double> lower{
  "darkroom/ui/overexposed", "lower", N_ ("lower threshold"), -12.69, -32, -4
};
inline const setting<double> upper{
  "darkroom/ui/overexposed", "upper", N_ ("upper threshold"), 99.99, 0, 100
};
inline const setting<double> threshold{
  "darkroom/ui/rawoverexposed", "threshold", N_ ("clipping threshold"), 1, 0, 2
};

inline const setting<int> margin{ "plugins/darkroom/ui",
                                  "border_size",
                                  N_ ("border around image in darkroom mode"),
                                  10,
                                  0,
                                  512 };
inline const setting<bool> cycle{ "darkroom/mouse",
                                  "middle_button_cycle_zoom_to_200_percent",
                                  N_ ("middle mouse button zooms to 200%"),
                                  true };
inline const setting<bool> assess{ "full_window", "color_assessment",
                                   N_ ("color assessment") };
inline const setting<double> border{
  "darkroom/ui",
  "color_assessment_total_border_width",
  N_ ("total border width relative to screen"),
  .2,
  .05,
  .4
};
inline const setting<double> white{ "darkroom/ui",
                                    "color_assessment_border_white_ratio",
                                    N_ ("white border ratio"),
                                    .4,
                                    .1,
                                    .9 };
}

namespace dt
{
class work_queue;
class darkroom;
class valid_edit;
struct canvas_frame;
struct canvas_transform;
struct sample_box;
void draw_sample (cairo_t *cr, const canvas_transform &map,
                  const sample_box &box, bool area, bool primary,
                  bool highlighted = false,
                  const std::array<float, 3> *swatch = nullptr);

class screen_picker
{
public:
  screen_picker (darkroom &room, work_queue &workers,
                 settings_store *preferences);
  ~screen_picker ();
  GtkWidget *widget () const;
  bool wanted () const;
  const sample_box *at (pixel_point widget, const canvas_transform &map) const;
  bool busy () const;
  void reset ();
  void refresh ();
  void retire ();
  void draw (GtkSnapshot *snapshot, const canvas_frame &frame);

private:
  struct state;
  std::shared_ptr<state> data;
};
}

namespace dt
{
class snapshot_panel
{
public:
  explicit snapshot_panel (darkroom &room);
  ~snapshot_panel ();
  GtkWidget *widget () const;
  void stop ();
  void refresh ();
  void capture ();
  void history_layout (GtkBox *bar);
  GtkToggleButton *history_compare (GtkBox *row, const valid_edit &step);
  bool busy () const;

private:
  struct state;
  std::shared_ptr<state> data;
};
}
