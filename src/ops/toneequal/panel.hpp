/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ops/toneequal/settings.h"
#include "ui/libs/modulegroups.hpp"

namespace dt::ops
{
panel_content toneequal_panel (const panel_context &, instance_id);
using toneequal_probe = std::function<void (point_in<space::input>,
                                            std::function<void (float)>)>;
void toneequal_preview (GtkWidget *panel,
                        std::optional<toneequal_reading> reading,
                        toneequal_probe probe = {});
}
