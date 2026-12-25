/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/view_router.hpp"

#include <glib/gi18n.h>

namespace dt
{
static panel_instance
_filmstrip (desk &d)
{
  auto strip = std::make_shared<thumb_table> (
      d.browse (), d.workers (), d.thumbnails (),
      [&d] (version_id id) { d.open (id); });
  strip->filmstrip (7);
  d.set_filmstrip (strip.get ());
  auto *widget = strip->widget ();
  return { widget, strip };
}

namespace parts
{
extern const part filmstrip{ .panels = { { .name = "filmstrip",
                                           .label = N_ ("filmstrip"),
                                           .views = { "darkroom", "map" },
                                           .side = panel_side::bottom,
                                           .position = 0,
                                           .build = _filmstrip,
                                           .heading = false } } };
}
}
