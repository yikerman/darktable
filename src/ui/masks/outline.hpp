/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ir/masks/shape.h"
#include "ui/gui/presenter.hpp"

namespace dt
{
// appends the outline in widget coordinates. a line ends in the circle of its
// last knot
void trace_shape (cairo_t *cr, const drawn_shape &shape,
                  const edit_projection &view, const canvas_transform &map);
// a line that is visible on any photograph
void paint_trace (cairo_t *cr, double strength = 1);
}
