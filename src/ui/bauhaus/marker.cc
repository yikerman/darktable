/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/bauhaus/controls.h"
#include "ui/gui/view_router.hpp"
#include <glib/gi18n.h>

namespace dt::parts
{
static const setting<int> shape{ "bauhaus",
                                 "marker_shape",
                                 N_ ("marker shape"),
                                 0,
                                 0,
                                 0,
                                 { { 0, N_ ("triangle") },
                                   { 1, N_ ("circle") },
                                   { 2, N_ ("diamond") },
                                   { 3, N_ ("bar") } } };
extern const part markers{
  .settings
  = { { "bauhaus",
        N_ ("sliders"),
        { &shape },
        [] (desk &d)
          {
            bauhaus::set_marker (d.window (),
                                 bauhaus::marker (d.settings ().get (shape)));
          } } }
};
}
