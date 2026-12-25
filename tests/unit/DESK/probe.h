/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ui/gui/view_router.hpp"

// what the parts of the fragment were told
struct probe_state
{
  int built = 0, dropped = 0, updated = 0, applied = 0, services = 0,
      headers = 0;
  bool stay = false;
  std::vector<std::vector<dt::version_id>> photos{};
  std::optional<dt::instance_id> module{};
};
inline probe_state probe;
extern const dt::setting<int> probe_level;
