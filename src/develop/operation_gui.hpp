/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "libs/modulegroups.hpp"

namespace dt
{
void append_operation_panels(std::vector<panel_definition> &panels);
panel_content field_panel(const panel_context &context, instance_id id, bool quick = false);
}
