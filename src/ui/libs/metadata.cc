/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/metadata_tags.hpp"
#include "ui/gui/view_router.hpp"

#include <glib/gi18n.h>

namespace dt
{
static panel_instance
_metadata (desk &d)
{
  auto *panel = metadata_panel (
      d.store (), d.events (), d.browse (), d.history (),
      [&d] { return d.targets (); },
      [&d] (std::string text) { d.report (text); });
  return { .widget = panel, .update = [panel] { refresh_metadata (panel); } };
}

namespace parts
{
extern const part metadata{
  .panels
  = { { .name = "metadata",
        .label = N_ ("metadata and tags"),
        .views = { "lighttable", "map" },
        .side = panel_side::right,
        .position = 30,
        .build = _metadata,
        .expanded = false,
        .help
        = "module-reference/utility-modules/shared/metadata-editor/" } }
};
}
}
