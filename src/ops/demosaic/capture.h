/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "runtime/operation.h"

namespace dt::ops
{
typed_settings capture_analysis (device_chain &, const image_buffer &,
                                 const bound_operation &,
                                 const operation_context &,
                                 const memory_budget &, std::stop_token);
}
