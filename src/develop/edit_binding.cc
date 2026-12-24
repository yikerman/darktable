/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "develop/edit_binding.h"
#include "operation_fields.inc"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace dt
{
const operation_spec &operation(std::string_view name)
{
  for(const auto *spec : operations())
    if(spec->name == name) return *spec;
  throw std::invalid_argument("unknown image operation");
}

operation_values defaults(std::string_view name)
{
  operation_values out{std::string(name)};
  for(const auto &field : operation(name).fields)
    if(!out.fields.emplace(field.key, field.initial).second)
      throw std::logic_error("duplicate operation field");
  return out;
}

operation_values preset(std::string_view name, const operation_preset &choice)
{
  auto out = defaults(name);
  for(const auto &[key, value] : choice.fields) out.fields.at(key) = value;
  if(!valid_operation(out)) throw std::logic_error("invalid operation preset");
  return out;
}

bool valid_operation(const operation_values &values)
{
  const auto &spec = operation(values.name);
  if(values.fields.size() != spec.fields.size()) return false;
  for(const auto &field : spec.fields)
  {
    const auto found = values.fields.find(field.key);
    if(found == values.fields.end() || found->second.index() != field.initial.index()) return false;
    const auto &v = found->second;
    if(const auto *x = std::get_if<float>(&v); x && !(*x >= field.min && *x <= field.max)) return false;
    if(const auto *i = std::get_if<std::int32_t>(&v))
    {
      if(*i < field.min || *i > field.max) return false;
      if(!field.choices.empty() && (*i < 0 || std::size_t(*i) >= field.choices.size())) return false;
    }
    if(const auto *a = std::get_if<std::vector<float>>(&v))
      if(!std::ranges::all_of(*a, [](float x) { return std::isfinite(x); })) return false;
    if(const auto *s = std::get_if<std::string>(&v); s && s->find('\0') != s->npos) return false;
  }
  return !spec.valid || spec.valid(values);
}

operation_support support_for(const operation_values &values, operation_grid grid)
{
  const auto support = operation(values.name).support;
  return support ? support(values, grid) : operation_support{};
}

std::size_t operation_scratch(const operation_values &values, std::size_t pixels, operation_grid grid)
{
  const auto s = support_for(values, grid);
  if(s.bytes_per_pixel > SIZE_MAX - s.managed_bytes_per_pixel) throw std::bad_alloc();
  const auto per_pixel = s.bytes_per_pixel + s.managed_bytes_per_pixel;
  if(pixels && per_pixel > (SIZE_MAX - s.fixed_bytes) / pixels) throw std::bad_alloc();
  return s.fixed_bytes + per_pixel * pixels;
}
}
