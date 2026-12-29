/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ir/edit_order.h"
#include "ops/spektrafilm/pack.h"

#include <ranges>

namespace dt::ops::film
{
// unrelated edits leave an older unbound passthrough intact
inline bool
needs_pack (const edit &before, const instance &item)
{
  if (!item.enabled || !item.params.is<spektrafilm_settings> ()
      || item.params.get<std::optional<asset_id>> ("pack"))
    return false;
  const auto *old = find_instance (before, item.id);
  return !old || !old->enabled || old->params != item.params;
}

inline valid_edit
bind_pack (const edit &before, const valid_edit &next,
           const installation &pack)
{
  std::optional<edit> bound;
  for (const auto &[index, item] : std::views::enumerate (next->stack))
    if (needs_pack (before, item))
      {
        const auto key = pack.key (item.params.get<bool> ("scan_film"));
        if (!key)
          continue;
        if (!bound)
          bound = *next;
        bound->stack[index].params.fields.at ("pack") = *key;
      }
  return bound ? checked (validate_order (std::move (*bound))) : next;
}
}
