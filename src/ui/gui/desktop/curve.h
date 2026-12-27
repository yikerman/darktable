/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/curve.h"
#include "ui/dtgtk/paint.hpp"
#include "ui/gui/desktop/input.h"

namespace dt
{
using curve_change = std::function<void (drag_phase, std::size_t selected,
                                         const curve_points &)>;

// coordinates are normalized to the graph. only the selected point moves.
GtkWidget *curve_editor (const char *label, curve_points points,
                         curve_change changed);
void set_curve (GtkWidget *curve, curve_points points);

enum class curve_style
{
  rgb,
  lab,
  base
};

struct curve_view
{
  interpolation method = interpolation::monotone_hermite;
  curve_style style = curve_style::rgb;
  double minimum = 0, maximum = 255, log_x = 0, log_y = 0;
  painter background{};
};

struct curve_actions
{
  curve_change changed;
  std::function<void ()> reset;
};

GtkWidget *curve_editor (const char *label, curve_points points,
                         curve_actions actions, curve_view view);
void set_curve (GtkWidget *curve, curve_points points, curve_view view);
void unbind_curve (GtkWidget *curve);
}
