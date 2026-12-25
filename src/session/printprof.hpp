/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "runtime/delivery.h"

namespace dt::printing
{
struct color_settings
{
  std::optional<bound_target> image{}, printer{};
  precision depth = precision::u16;
  bool paper = false;
};

void validate_color (const bound_target &image,
                     const color_settings &settings);
// both RGB. the corners of a gamut alone do not matter to a picture
bool printer_exceeds (const bound_target &image, const bound_target &printer);
encoded_image print_pixels (const render_request &request,
                            const evaluated_image &image,
                            const color_settings &settings);
render_frame print_proof (const render_request &request,
                          const encoded_image &codes,
                          const color_settings &settings,
                          const bound_target &monitor);
}
