/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/encoded_image.h"
#include <functional>
#include <stop_token>

namespace dt
{
// physical points from the top-left of the page
struct pdf_rect
{
  double x, y, width, height;
};

struct pdf_photo
{
  encoded_image image;
  pdf_rect position, clip;
  bool device_codes;
};

// consume one opaque photo at a time, including the last page resource
void write_pdf_sheet (int fd, double width, double height, std::size_t count,
                      const std::function<pdf_photo (std::size_t)> &load,
                      std::stop_token stop = {});
}
