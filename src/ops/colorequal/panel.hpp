/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ops/colorequal/readings.h"
#include "ui/libs/modulegroups.hpp"

namespace dt::ops
{
using hue_receiver = std::function<void (std::optional<colorequal_pick>)>;
using hue_picker = std::function<void (bool area, hue_receiver)>;

void colorequal_picker (GtkWidget *panel, hue_picker request);
void colorequal_reading (GtkWidget *panel, bool ready,
                         std::optional<colorequal_hsb> value);
bool colorequal_scroll (GtkWidget *panel, GdkModifierType modifiers,
                        double steps);
}
