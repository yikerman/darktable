/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ops/crop/settings.h"

namespace dt
{
struct panel_context;
namespace ops
{
crop_settings crop_defaults (const panel_context &context);
}
}
