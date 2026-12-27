/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "catalog/file_ops.h"

namespace dt
{
// a cache entry is another binding of the same source. editing it never
// creates a second catalog, revision or version
void make_local_copy (catalog_store &store, edit_events &events,
                      source_id source, std::stop_token stop = {});
// false when the original is unavailable, leaving its copy in place
[[nodiscard]] bool drop_local_copy (catalog_store &store, edit_events &events,
                                    source_id source,
                                    std::stop_token stop = {});
}
