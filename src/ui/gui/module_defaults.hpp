/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ir/edit.h"

#include <optional>
#include <string_view>

namespace dt
{
struct panel_context;

settings module_defaults (const panel_context &, std::string_view operation,
                          std::optional<instance_id> resetting = {});
const char *module_unavailable (const panel_context &,
                                std::string_view operation);
const char *module_warning (const panel_context &, const instance &);
}
