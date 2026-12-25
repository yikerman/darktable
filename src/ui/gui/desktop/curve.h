/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ui/gui/desktop/input.h"
#include <vector>

namespace dt
{
struct knot
{
  double x, y;
  bool operator== (const knot &) const = default;
};

using curve_points = std::vector<knot>;
using curve_change = std::function<void (drag_phase, std::size_t selected,
                                         const curve_points &)>;

// coordinates are normalized to the graph. only the selected point moves.
GtkWidget *curve_editor (const char *label, curve_points points,
                         curve_change changed);
void set_curve (GtkWidget *curve, curve_points points);
void unbind_curve (GtkWidget *curve);
}
