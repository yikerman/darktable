/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ui/gui/desktop/input.h"

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dt::bauhaus
{
struct limits
{
  double min = 0, max = 0, step = 0, reset = 0;
  unsigned digits = 0;
  double soft_min = min, soft_max = max;
  std::string suffix{};
  bool logarithmic = false;
  double reciprocal_step = 0;
  bool zoom_step = true;
  bool strict_entry = false;

  bool operator== (const limits &) const = default;
  bool accepts (double value) const;

  // zero step follows the displayed range, including after zooming
  double increment (double lo, double hi) const;
  double stepped (double value, double steps, double lo, double hi,
                  GdkModifierType mods = {}) const;
  double quantize (double value) const;
};

GtkWidget *picker_button (const char *label, std::optional<float> shade = {});
GtkWidget *add_picker (GtkWidget *slider, const char *label);

enum class marker
{
  triangle,
  circle,
  diamond,
  bar
};
void set_marker (GtkWindow *window, marker shape);

struct stop
{
  double position;
  GdkRGBA color;
};

using change = std::function<void (drag_phase, double)>;
using range_change
    = std::function<void (drag_phase, const std::vector<double> &)>;

// begin reports the starting value. each edit ends once, or cancels with the
// original value.
GtkWidget *slider (const char *label, limits bounds, double value,
                   change changed, std::vector<stop> gradient = {});
GtkWidget *range (const char *label, limits bounds, std::vector<double> reset,
                  std::vector<double> values, range_change changed,
                  std::vector<stop> gradient = {});

// display refreshes are silent. replacing the callback cancels a drag on the
// old binding.
void set_label (GtkWidget *slider, const char *label);
void set_value (GtkWidget *slider, double value);
void set_value (GtkWidget *slider, double value, const limits &bounds);
double value (GtkWidget *slider);
std::string value_text (GtkWidget *slider);
void set_range (GtkWidget *range, std::vector<double> values);
void set_change (GtkWidget *slider, change changed);
void set_range_change (GtkWidget *range, range_change changed);
void set_gradient (GtkWidget *control, std::vector<stop> gradient);
void set_hue_gradient (GtkWidget *slider);
GtkWidget *track (GtkWidget *control);
GtkSpinButton *entry (GtkWidget *control);
void open_editor (GtkWidget *control);
limits visible_limits (GtkWidget *control);
bool is_slider (GtkWidget *widget);
bool changed (GtkWidget *widget);
void reset_zoom (GtkWidget *slider);

// return false if there is no matching automatic preset for this field
void set_preset (GtkWidget *control, std::function<bool ()> apply);
void reset (GtkWidget *control);

struct option
{
  int id;
  std::string label;
};

struct selection
{
  std::span<const int> ids;
  unsigned selected, reset;

  int stepped (double steps) const;
};

// the option IDs are borrowed until the chooser changes
std::optional<selection> offered (GtkWidget *widget);
void open_chooser (GtkWidget *chooser);
GtkWidget *chooser (const char *label, const std::vector<option> &options,
                    int selected, std::function<void (int)> changed,
                    std::optional<int> reset = {},
                    std::function<void (std::string_view)> custom = {});
// typed input picks a unique match, otherwise an editable chooser receives the
// text
bool choose_text (GtkWidget *chooser, std::string_view text);
// replace the available choices without publishing an edit
void set_choices (GtkWidget *chooser, const std::vector<option> &options,
                  int selected, std::optional<int> reset = {});
void set_choice (GtkWidget *chooser, int selected);
// the custom value remains available only while selected
void set_custom_choice (GtkWidget *chooser, const option &value);
void append_choice (GtkWidget *chooser, const option &item);
// while the list is open only its final choice changes the collection
void mute_scrolling (GtkWidget *chooser);
}
