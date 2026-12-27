/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/bound_target.h"
#include "core/encoded_image.h"

namespace dt
{
std::optional<cicp_tags> output_cicp (const bound_target &target);
std::optional<pinned_asset> output_icc (const bound_target &target);
// for containers that require ICC even when delivery specifies cICP alone
pinned_asset embedded_icc (const encoded_image &image);
}
