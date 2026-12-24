/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "common/catalog_source.h"

namespace dt::catalog_detail
{
std::filesystem::path location(const std::filesystem::path &path);
bool reserved(catalog_write &tx, const std::filesystem::path &path);
catalog_change affected(catalog_write &tx, source_id source);
version_id bind_source(catalog_write &tx, source_id source, const std::filesystem::path &location,
                       catalog_change &notice);
}
