/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "session/edited_export.h"

namespace dt
{
// explicit snapshot beside the original. never opens an existing sidecar
file_result write_sidecar (const std::filesystem::path &original,
                           const export_metadata &selected,
                           std::stop_token stop = {});
}
