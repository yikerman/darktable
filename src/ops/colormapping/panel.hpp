/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ops/colormapping/settings.h"
#include "ui/libs/modulegroups.hpp"

namespace dt::ops
{
// acquire_palette on the full input of this snapshot. complete on the main
// thread, with no palette on cancellation or failure
using palette_request = std::function<void (
    instance_id, edit_session::snapshot, int,
    std::function<void (std::optional<mapping_palette>)>)>;

panel_content colormapping_panel (const panel_context &, instance_id);
panel_content colormapping_panel (const panel_context &, instance_id,
                                  palette_request);
settings colormapping_defaults (const panel_context &, instance_id);
}
