/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "session/jobs/export_batch.h"
#include "ui/libs/utility.hpp"

namespace dt
{
struct action_call;
class catalog_store;
}

namespace dt::labels
{
extern const setting<bool> omit_hierarchy, ask_delete, pretty_location;
std::string encode_metadata (const metadata_fields &values);
metadata_fields decode_metadata (const std::string &value);
std::vector<std::string> split_tags (std::string_view input);
std::string join_tags (const std::set<std::string> &words);
field_list editor_fields (desk &d);
void update_variables (desk &d, const field_list &fields);
std::map<std::string, metadata_fields> metadata_presets (catalog_store &store);
std::map<std::string, std::vector<std::string>>
tag_presets (catalog_store &store);
panel_presets information_presets (desk &d);
void filter_metadata (const settings_store &settings, export_settings &output);
field_list information_fields (desk &d);
void metadata_preferences (desk &d, bool editor);
field_list ordered_fields (const settings_store &settings, bool editor,
                           field_list fields);
panel_instance metadata (desk &d);
panel_instance information (desk &d);
panel_instance tagging (desk &d);
void bind_row_move (GtkWidget *row, GtkWidget *container,
                    std::function<bool (GtkWidget *, double)> receive);
void tag_preferences (desk &d);
void tag (const action_call &call);
void repeat_tag (const action_call &call);

inline const setting<bool> show_milliseconds{
  "lighttable/ui", "milliseconds", N_ ("show image time with milliseconds")
};
}
