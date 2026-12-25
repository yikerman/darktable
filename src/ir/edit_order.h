/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ir/edit.h"

namespace dt
{
enum class order_error
{
  none,
  missing_instance,
  duplicate_instance,
  wrong_stage,
  invalid_overlay,
  missing_mask,
  duplicate_mask,
  forward_mask,
  cyclic_mask,
  invalid_range
};

[[nodiscard]] order_error validate_order (const edit &image,
                                          std::vector<mask_id> *children_first
                                          = nullptr);

// the leading instances that turn the codes of a sensor into rgb
[[nodiscard]] std::size_t sensor_steps (const edit &image);
// the instance before which an operation finds the picture that it reads, or
// none for the end of the stack
[[nodiscard]] std::optional<instance_id>
place_for (const edit &image, const operation_spec &added);

// a missing destination means the end of the stack. rejected changes leave the
// edit intact
[[nodiscard]] order_error
insert_instance (edit &image, instance item,
                 std::optional<instance_id> before = {},
                 std::map<mask_id, mask> produced = {});
[[nodiscard]] order_error remove_instance (edit &image, instance_id id);
[[nodiscard]] order_error move_instance (edit &image, instance_id id,
                                         std::optional<instance_id> before
                                         = {});

// a detached fragment must close over its own mask and local stage references
[[nodiscard]] order_error append_instances (edit &image, const edit &fragment,
                                            instance_id first_new,
                                            mask_id first_new_mask);

// copy [first, last] immediately after last. the caller reserves consecutive
// fresh IDs across history branches, in stack order for instances and ID order
// for their masks
[[nodiscard]] order_error duplicate_instances (edit &image, instance_id first,
                                               instance_id last,
                                               instance_id first_new,
                                               mask_id first_new_mask);
}
