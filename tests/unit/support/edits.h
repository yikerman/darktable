/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ir/edit_order.h"

namespace dt::cases
{
// an edit that a test wrote down correctly
inline valid_edit
valid (edit image = {})
{
  return present (validate_order (std::move (image)));
}

inline valid_fragment
fragment (const edit &image)
{
  return present (validate_fragment ({ image.stack, image.masks }));
}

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
