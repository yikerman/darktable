/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "develop/render/evaluate.h"

namespace dt
{
edit initial_edit(const decoded_image &image);
pixel_rect photo_bounds(const edit &image, const decoded_image &original,
                        const render_options &options = {});
exposure_facts camera_exposure(const decoded_image &image);

evaluated_image evaluate_photo(request_ptr request, const decoded_image &original,
                               std::size_t retained_limit = 512u * 1024 * 1024);
}
