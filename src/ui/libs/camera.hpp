/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "session/cups_print.hpp"
#include "ui/gui/view_router.hpp"

namespace dt
{
part handoff_part (printing::service printers);

namespace parts
{
extern const part handoff;
}
}
