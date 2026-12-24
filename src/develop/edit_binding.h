/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "common/color_types.h"
#include "common/identity.h"
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace dt
{
using field_value = std::variant<float, std::int32_t, bool, std::string, std::vector<float>,
                                 std::optional<asset_id>>;

// only the operation name and its authored values are part of a revision
struct operation_values
{
  std::string name;
  std::map<std::string, field_value, std::less<>> fields{};
  bool operator==(const operation_values &) const = default;

  template<typename T = float> const T &get(std::string_view key) const
  {
    return std::get<T>(fields.find(key)->second);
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
  std::size_t managed_bytes_per_pixel = 0; // reserved by device_chain on allocation
};

struct operation_preset
{
  const char *label;
  std::map<std::string, field_value, std::less<>> fields;
};

struct operation_spec
{
  const char *name, *label;
  color_model model;
  std::vector<field_spec> fields;
  operation_support (*support)(const operation_values &, operation_grid grid) = nullptr;
  bool (*valid)(const operation_values &) = nullptr;
  bool uses_target = false;
  bool blend = true;
  std::vector<operation_preset> presets{};
};

std::span<const operation_spec *const> operations();
const operation_spec &operation(std::string_view name);
operation_values defaults(std::string_view name);
operation_values preset(std::string_view name, const operation_preset &choice);
bool valid_operation(const operation_values &values);
operation_support support_for(const operation_values &values, operation_grid grid);
std::size_t operation_scratch(const operation_values &values, std::size_t pixels, operation_grid grid);
}
