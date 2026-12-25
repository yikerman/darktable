/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/color_types.h"
#include "core/contract.hpp"
#include "core/identity.h"
#include "ir/masks/shape.h"
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace dt
{
// an ordered list of entries with their own fields, such as strokes
struct operation_record;
using field_value = std::variant<float, std::int32_t, bool, std::string,
                                 std::vector<float>, std::optional<asset_id>,
                                 drawn_shape, std::vector<operation_record>>;

using operation_fields = std::map<std::string, field_value, std::less<>>;

// a valid edit has every declared field with the declared type
template <typename T>
const T &
field_of (const operation_fields &fields, std::string_view key)
{
  const auto found = fields.find (key);
  const T *value
      = found == fields.end () ? nullptr : std::get_if<T> (&found->second);
  if (!value)
    broken_contract ("no such operation field: " + std::string (key));
  return *value;
}

struct operation_record
{
  operation_fields fields{};
  bool operator== (const operation_record &other) const;

  template <typename T = float>
  const T &
  get (std::string_view key) const
  {
    return field_of<T> (fields, key);
  }
};

inline bool
operation_record::operator== (const operation_record &other) const
{
  return fields == other.fields;
}

// only the operation name and its authored values are part of a revision
struct operation_values
{
  std::string name;
  operation_fields fields{};
  bool operator== (const operation_values &) const = default;

  template <typename T = float>
  const T &
  get (std::string_view key) const
  {
    return field_of<T> (fields, key);
  }
};

struct field_spec
{
  const char *key, *label;
  field_value initial;
  double min = 0, max = 1, step = .01;
  unsigned digits = 2;
  std::vector<const char *> choices{};
  double display_scale = 1; // min, max and step are in authored units
  const char *tooltip = nullptr;
  double soft_min = min, soft_max = max;
  // the fields of each entry in a list of records. entries hold no lists of
  // records and no assets, so every asset is found at the top level
  std::vector<field_spec> record{};
};

// the complete input of an operation, even if only a window of it is computed
struct operation_frame
{
  rect_in<space::input> bounds;
  double scale = 1; // samples of this frame for one of the original
};

// memory for the kernels of an operation besides its input and output
struct operation_memory
{
  std::size_t bytes_per_pixel = 0, fixed_bytes = 0;
  std::size_t managed_bytes_per_pixel
      = 0; // reserved by device_chain on allocation
};

using input_area = rect_in<space::input>;
using output_area = rect_in<space::output>;
using frame_change = transform<space::input, space::output>;

// the needs of an operation whose samples depend on a neighborhood
inline input_area
around (output_area window, std::int64_t reach, const operation_frame &frame)
{
  return grown (next (window), reach, frame.bounds);
}

struct operation_preset
{
  const char *label;
  operation_fields fields;
};

// takes the fields of one saved version to the next, preserving the result.
// a missing or differently typed field may throw from at() or std::get, which
// rejects the edit. a step never changes once an edit was saved with it
using operation_upgrade = void (*) (operation_fields &);
void rename_field (operation_fields &fields, const std::string &from,
                   std::string to);

struct operation_spec
{
  const char *name, *label;
  color_model model;
  std::vector<field_spec> fields{};
  // the input samples that decide a window of the output, both in their
  // complete frames. too many are correct, too few are not. without it, each
  // sample needs only itself. an operation that depends on everything returns
  // the frame
  input_area (*needs) (const operation_values &, const operation_frame &,
                       output_area window) = nullptr;
  operation_memory (*memory) (const operation_values &,
                              const operation_frame &) = nullptr;
  // for an operation whose output has another frame than its input. it states
  // its needs as well, and never blends. its kernel computes the window in
  // operation_context::window, and runs on each mask and detail plane too, so
  // that they follow the photograph. what a mask shows beside it is 0
  frame_change (*geometry) (const operation_values &, const operation_frame &)
      = nullptr;
  bool (*valid) (const operation_values &) = nullptr;
  bool uses_target = false;
  std::vector<operation_preset> presets{};
  std::vector<operation_upgrade>
      upgrades{}; // from version 1 to 2, 2 to 3 and so on
  // settings of a diagnostic picture that a view can request in place of the
  // result. they never belong to an edit. the picture is computed for the
  // whole frame, which it can measure
  std::vector<field_spec> view{};

  std::uint32_t
  version () const
  {
    return 1 + upgrades.size ();
  }
};

// the generated list of src/ops, linked by the program. a test can define its
// own
std::span<const operation_spec *const> operations ();
const operation_spec &operation (std::string_view name);
operation_fields defaults (std::span<const field_spec> fields);
operation_values defaults (std::string_view name);
operation_values preset (std::string_view name,
                         const operation_preset &choice);
bool valid_fields (const operation_fields &values,
                   std::span<const field_spec> fields);
bool valid_operation (const operation_values &values);
// bring saved values to the current version. they still need validation
void upgrade_operation (operation_values &values, std::uint32_t version);
input_area needed_input (const operation_values &values,
                         const operation_frame &frame, output_area window);
operation_memory memory_for (const operation_values &values,
                             const operation_frame &frame);
// all memory of a call that reads the given number of samples
std::size_t operation_scratch (const operation_values &values,
                               std::size_t pixels,
                               const operation_frame &frame);
}
