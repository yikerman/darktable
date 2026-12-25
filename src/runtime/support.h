/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "runtime/spatial.h"

namespace dt
{
class device_chain;
// apply in reverse stack order. the remote part of a clone can itself
// depend on earlier repairs. unknown footprints require the complete image.
// output lies in the operation's output frame.
pixel_rect required_input (const settings &params, pixel_rect frame,
                           pixel_rect output, double scale = 1);

image_buffer apply_blur (const image_buffer &input, blur params,
                         pixel_rect output, device_chain *chain = nullptr);
image_buffer apply_clone (const image_buffer &input, clone_patch params,
                          pixel_rect output, device_chain *chain = nullptr);
image_buffer apply_noise (const image_buffer &input, seeded_noise params,
                          pixel_rect output, device_chain *chain = nullptr);
}
