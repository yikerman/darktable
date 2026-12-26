/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "runtime/photo.h"
#include "tests/laws/generate.hpp"

namespace dt::laws
{
// an original without a file, and all that an edit of it can refer to
struct photograph
{
  decoded_image original;
  revision_resources available;
};
photograph any_photograph (dice &);

// it begins with the initial edit of the photograph and keeps each change that
// is valid
valid_edit any_edit (dice &, const photograph &);
// the same edit after one more change
valid_edit any_change (dice &, const photograph &, const valid_edit &);
// some part of the picture on some grid, with masks and measurements
render_options any_options (dice &, const edit &, const decoded_image &);

std::string describe (const edit &);
std::string describe (const render_options &);
}
