/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/curve.h"
#include "ui/dtgtk/paint.hpp"
#include "ui/gui/desktop/input.h"
#include <optional>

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

struct graph_sizing
{
  int height = 0; // square until resized
  int minimum = 100, maximum = 600;
  std::function<void (int)> save{};
};

void bind_graph (GtkWidget *area, graph_sizing size, input_handlers handlers);
void draw_graph_handle (GtkWidget *area, const paint_context &ctx);

struct curve_actions
{
  curve_change changed;
  std::function<void ()> reset;
  std::optional<graph_sizing> size{};
};

GtkWidget *curve_editor (const char *label, curve_points points,
                         curve_actions actions, curve_view view);
void set_curve (GtkWidget *curve, curve_points points, curve_view view);
void unbind_curve (GtkWidget *curve);
}
