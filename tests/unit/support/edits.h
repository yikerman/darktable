/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ir/edit_binding.h"

namespace dt::cases
{
// change one setting of a saved operation, whatever its other values are
template <operation_settings T, class V>
void
set (operation_values &saved, V T::*member, std::type_identity_t<V> value)
{
  auto settings = saved.as<T> ();
  settings.*member = value;
  saved = settings;
}
}
