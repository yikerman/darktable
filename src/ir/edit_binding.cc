/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_binding.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace dt
{
const operation_spec &
operation (std::string_view name)
{
  for (const auto *spec : operations ())
    if (spec->name == name)
      return *spec;
  throw std::invalid_argument ("unknown image operation: "
                               + std::string (name));
}

operation_fields
defaults (std::span<const field_spec> fields)
{
  operation_fields out;
  for (const auto &field : fields)
    if (!out.emplace (field.key, field.initial).second)
      throw std::logic_error ("duplicate operation field");
  return out;
}

operation_values
defaults (std::string_view name)
{
  return { std::string (name), defaults (operation (name).fields) };
}

operation_values
preset (std::string_view name, const operation_preset &choice)
{
  auto out = defaults (name);
  for (const auto &[key, value] : choice.fields)
    out.fields.at (key) = value;
  if (!valid_operation (out))
    throw std::logic_error ("invalid operation preset");
  return out;
}

bool
valid_fields (const operation_fields &values,
              std::span<const field_spec> fields)
{
  if (values.size () != fields.size ())
    return false;
  for (const auto &field : fields)
    {
      const auto found = values.find (field.key);
      if (found == values.end ()
          || found->second.index () != field.initial.index ())
        return false;
      const auto &v = found->second;
      if (const auto *x = std::get_if<float> (&v);
          x && !(*x >= field.min && *x <= field.max))
        return false;
      if (const auto *i = std::get_if<std::int32_t> (&v))
        {
          if (*i < field.min || *i > field.max)
            return false;
          if (!field.choices.empty ()
              && (*i < 0 || std::size_t (*i) >= field.choices.size ()))
            return false;
        }
      if (const auto *a = std::get_if<std::vector<float>> (&v))
        if (!std::ranges::all_of (*a,
                                  [] (float x) { return std::isfinite (x); }))
          return false;
      if (const auto *s = std::get_if<std::string> (&v);
          s && s->find ('\0') != s->npos)
        return false;
      if (const auto *shape = std::get_if<drawn_shape> (&v);
          shape && !valid_shape (*shape))
        return false;
      if (const auto *entries
          = std::get_if<std::vector<operation_record>> (&v))
        if (entries->size () > 65536
            || !std::ranges::all_of (
                *entries, [&] (const auto &e)
                  { return valid_fields (e.fields, field.record); }))
          return false;
    }
  return true;
}

bool
valid_operation (const operation_values &values)
{
  const auto &spec = operation (values.name);
  return valid_fields (values.fields, spec.fields)
         && (!spec.valid || spec.valid (values));
}

void
rename_field (operation_fields &fields, const std::string &from,
              std::string to)
{
  auto field = fields.extract (from);
  if (field.empty ())
    throw std::out_of_range ("missing operation field");
  field.key () = std::move (to);
  if (!fields.insert (std::move (field)).inserted)
    throw std::out_of_range ("duplicate operation field");
}

void
upgrade_operation (operation_values &values, std::uint32_t version)
{
  const auto &spec = operation (values.name);
  if (version < 1)
    throw std::invalid_argument ("invalid operation version");
  if (version > spec.version ())
    throw std::invalid_argument (
        values.name + " settings were saved by a newer version of darktable");
  try
    {
      for (const auto step : std::span (spec.upgrades).subspan (version - 1))
        step (values.fields);
    }
  catch (const std::out_of_range &)
    {
      throw std::invalid_argument ("invalid saved operation fields");
    }
  catch (const std::bad_variant_access &)
    {
      throw std::invalid_argument ("invalid saved operation fields");
    }
}

input_area
needed_input (const operation_values &values, const operation_frame &frame,
              output_area window)
{
  const auto &spec = operation (values.name);
  if (spec.needs)
    return spec.needs (values, frame, window);
  pre (!spec.geometry);
  return tag<space::input> (window);
}

operation_memory
memory_for (const operation_values &values, const operation_frame &frame)
{
  const auto memory = operation (values.name).memory;
  return memory ? memory (values, frame) : operation_memory{};
}

std::size_t
operation_scratch (const operation_values &values, std::size_t pixels,
                   const operation_frame &frame)
{
  const auto s = memory_for (values, frame);
  if (s.bytes_per_pixel > SIZE_MAX - s.managed_bytes_per_pixel)
    throw std::bad_alloc ();
  const auto per_pixel = s.bytes_per_pixel + s.managed_bytes_per_pixel;
  if (pixels && per_pixel > (SIZE_MAX - s.fixed_bytes) / pixels)
    throw std::bad_alloc ();
  return s.fixed_bytes + per_pixel * pixels;
}
}
