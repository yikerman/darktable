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
namespace labels
{
const setting<bool> omit_hierarchy{ "tagging", "omit_tag_hierarchy",
                                    N_ ("omit hierarchy in simple tag lists"),
                                    false };
const setting<bool> ask_delete{ "plugins/lighttable/tagging",
                                "ask_before_delete_tag",
                                N_ ("ask before deleting a tag"), true };
const setting<bool> pretty_location{ "plugins/lighttable/metadata_view",
                                     "pretty_location",
                                     N_ ("pretty print the image location"),
                                     true };
}

namespace parts
{
extern const part metadata{
  .panels
  = { { .name = "metadata",
        .label = N_ ("metadata editor"),
        .views = { "lighttable", "tethering" },
        .side = panel_side::right,
        .position = 30,
        .build = labels::metadata,
        .expanded = false,
        .help = "module-reference/utility-modules/shared/metadata-editor/" },
      { .name = "tagging",
        .label = N_ ("tagging"),
        .views = { "lighttable", "darkroom", "map", "tethering" },
        .side = panel_side::right,
        .position = 35,
        .build = labels::tagging,
        .expanded = false,
        .help = "module-reference/utility-modules/shared/tagging/" },
      { .name = "metadata_view",
        .label = N_ ("image information"),
        .views = {},
        .side = panel_side::left,
        .position = 299,
        .build = labels::information,
        .expanded = false,
        .help
        = "module-reference/utility-modules/shared/image-information/" } },
  .settings = { { "tagging",
                  N_ ("tagging and metadata"),
                  { &labels::omit_hierarchy, &labels::ask_delete,
                    &labels::pretty_location } } }
};
}
}
