/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/color_types.h"
#include "core/contract.h"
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
struct pixel_point;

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

// dimensions cover the full operation input, even for a partial realization
struct operation_grid
{
  int width, height;
  double scale = 1;
};

struct operation_support
{
  // negative radius means the whole domain, including scan-ordered work
  int radius = 0;
  std::size_t bytes_per_pixel = 0, fixed_bytes = 0;
  std::size_t managed_bytes_per_pixel
      = 0; // reserved by device_chain on allocation
};

// for an operation whose output has another frame than its input. it never
// blends. its kernel computes the window in operation_context::output, and is
// called for each mask and detail plane as well as for the photograph.
// integers are sample centers, and input is the complete input frame.
// laws: reverse(forward(p)) == p. an input sample lies in bounds after forward
// exactly if the output shows it. straight lines remain straight
struct operation_geometry
{
  pixel_rect (*bounds) (const operation_values &, pixel_rect input);
  pixel_point (*forward) (const operation_values &, pixel_rect input,
                          pixel_point);
  pixel_point (*reverse) (const operation_values &, pixel_rect input,
                          pixel_point);
};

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
  operation_support (*support) (const operation_values &, operation_grid grid)
      = nullptr;
  bool (*valid) (const operation_values &) = nullptr;
  bool uses_target = false;
  bool blend = true;
  std::vector<operation_preset> presets{};
  std::vector<operation_upgrade>
      upgrades{}; // from version 1 to 2, 2 to 3 and so on
  std::optional<operation_geometry> geometry{};
  // input samples that decide the output window, both in the frame. it covers
  // the window. without it, the support radius applies to each sample
  pixel_rect (*region) (const operation_values &, pixel_rect frame,
                        pixel_rect output, double scale) = nullptr;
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
operation_support support_for (const operation_values &values,
                               operation_grid grid);
std::size_t operation_scratch (const operation_values &values,
                               std::size_t pixels, operation_grid grid);
}
