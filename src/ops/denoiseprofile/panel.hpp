/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ui/libs/modulegroups.hpp"

namespace dt::ops
{
panel_content denoiseprofile_panel (const panel_context &context,
                                    instance_id id);
void denoiseprofile_reading (GtkWidget *panel,
                             std::optional<std::array<float, 3>> variance);
}
