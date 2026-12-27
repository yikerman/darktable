/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/views/preview.hpp"

#include <algorithm>

namespace dt
{
std::vector<action_spec>
color_labels ()
{
  constexpr std::array labels{ N_ ("red"),    N_ ("yellow"),
                               N_ ("green"),  N_ ("blue"),
                               N_ ("purple"), N_ ("clear color labels") };
  std::vector<action_spec> list;
  for (int i = 0; i < 6; ++i)
    {
      action_spec action{
        "label/" + std::to_string (i), labels[i],
        [i] (const action_call &c)
          {
            auto &d = c.host;
            const auto &ids = c.photos.versions;
            if (ids.empty ())
              return;
            facts_patch patch;
            if (i < 5)
              patch.labels[i] = !std::ranges::all_of (
                  ids,
                  [&] (version_id id)
                    {
                      return read_facts (d.store (), id).labels.contains (i);
                    });
            else
              for (int label = 0; label < 5; ++label)
                patch.labels[label] = false;
            d.history ().record (
                change_facts (d.store (), d.events (), ids, patch));
          }
      };
      if (i < 5)
        action.keys.push_back ({ GDK_KEY_F1 + guint (i) });
      list.push_back (std::move (action));
    }
  return list;
}
}
