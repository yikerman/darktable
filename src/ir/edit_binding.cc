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
static pixel_point
_extent (pixel_rect bounds, control_units units)
{
  if (units == control_units::axes)
    return { double (bounds.width), double (bounds.height) };
  const double size = std::max (bounds.width, bounds.height);
  return { size, size };
}

pixel_point
control_projection::convert (pixel_point point, control_space to,
                             control_units units) const
{
  const bool forward = to == control_space::input;
  const auto from = forward ? original : next (input.bounds);
  const auto dest = forward ? next (input.bounds) : original;
  const auto a = _extent (from, units), b = _extent (dest, units);
  // axis fractions start at the edge, long-side fractions at the first sample
  const double offset = units == control_units::axes ? .5 : 0;
  const pixel_point pixel{ from.x + point.x * a.x - offset,
                           from.y + point.y * a.y - offset };
  const auto mapped = forward
                          ? next (input.forward (tag<space::input> (pixel)))
                          : input.reverse (tag<space::output> (pixel));
  return { (mapped.x - dest.x + offset) / b.x,
           (mapped.y - dest.y + offset) / b.y };
}

bool
control_projection::round_trips (pixel_point local, pixel_point stored,
                                 control_units units) const
{
  constexpr double tolerance = .01; // native pixels
  const auto projected = convert (stored, control_space::input, units);
  const auto size = _extent (input.bounds, units);
  return std::hypot ((projected.x - local.x) * size.x,
                     (projected.y - local.y) * size.y)
         <= tolerance;
}

const operation_spec *
find_operation (std::string_view name)
{
  for (const auto *spec : operations ())
    if (spec->name == name)
      return spec;
  return nullptr;
}

const operation_spec &
operation (std::string_view name)
{
  return present (find_operation (name));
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

void
operation_values::patch (const operation_fields &changes)
{
  if (const auto couple = operation (name).couple;
      couple && changes.size () < fields.size ())
    couple (*this, changes);
  for (const auto &[key, value] : changes)
    fields.at (key) = value;
}

operation_values
preset (std::string_view name, const operation_preset &choice)
{
  return { std::string (name), choice.fields };
}

// of a text, an array or a list
static constexpr std::size_t max_field_items = 65536;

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
          x && !(*x >= float (field.min) && *x <= float (field.max)))
        return false;
      if (const auto *i = std::get_if<std::int32_t> (&v);
          i && (*i < field.min || *i > field.max))
        return false;
      if (const auto *a = std::get_if<std::vector<float>> (&v))
        if (a->size () > max_field_items
            || !std::ranges::all_of (*a, [] (float x)
                                       { return std::isfinite (x); }))
          return false;
      if (const auto *s = std::get_if<std::string> (&v);
          s && (s->size () > max_field_items || s->find ('\0') != s->npos))
        return false;
      if (const auto *shape = std::get_if<drawn_shape> (&v);
          shape && !valid_shape (*shape))
        return false;
      if (const auto *entries
          = std::get_if<std::vector<operation_record>> (&v))
        if (entries->size () > max_field_items
            || !std::ranges::all_of (
                *entries, [&] (const auto &e)
                  { return valid_fields (e.fields, field.record); }))
          return false;
    }
  return true;
}

std::optional<typed_settings>
parameter_spec::parse (const operation_fields &saved) const
{
  return valid_fields (saved, fields) ? read (saved) : std::nullopt;
}

std::optional<bound_operation>
bind_operation (const operation_values &values)
{
  const auto *spec = find_operation (values.name);
  auto settings = spec ? spec->parse (values.fields) : std::nullopt;
  if (!settings)
    return {};
  return bound_operation{ spec, *std::move (settings) };
}

const layer_source *
layer_of (const operation_values &values)
{
  for (const auto &[key, value] : values.fields)
    if (const auto *layer = std::get_if<layer_source> (&value))
      return layer;
  return nullptr;
}

layer_source *
layer_of (operation_values &values)
{
  return const_cast<layer_source *> (layer_of (std::as_const (values)));
}

bool
valid_operation (const operation_values &values)
{
  return bind_operation (values).has_value ();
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
  const auto *spec = find_operation (values.name);
  if (!spec)
    throw std::invalid_argument ("unknown image operation: " + values.name);
  if (version < 1)
    throw std::invalid_argument ("invalid operation version");
  if (version > spec->version ())
    throw std::invalid_argument (
        values.name + " settings were saved by a newer version of darktable");
  try
    {
      for (const auto step : std::span (spec->upgrades).subspan (version - 1))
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
bound_operation::needs (const operation_frame &frame, output_area window) const
{
  return spec->needs ? spec->needs (settings, frame, window) : next (window);
}

operation_memory
bound_operation::memory (const operation_frame &frame) const
{
  return spec->memory ? spec->memory (settings, frame) : operation_memory{};
}

frame_change
bound_operation::geometry (const operation_frame &frame) const
{
  auto change = spec->geometry ? spec->geometry (settings, frame)
                               : unchanged (frame.bounds);
  post (!spec->fixed_bounds || next (change.bounds) == frame.bounds);
  return change;
}

const char *
bound_operation::lacks (const input_traits &original) const
{
  return spec->lacks ? spec->lacks (settings, original) : nullptr;
}

bool
bound_operation::unique () const
{
  return spec->unique && spec->unique (settings);
}

sensor_levels
bound_operation::saturation (const operation_frame &frame,
                             const sensor_levels &input) const
{
  return spec->saturation ? spec->saturation (settings, frame, input) : input;
}

bool
bound_operation::histogram () const
{
  return spec->histogram && spec->histogram (settings);
}

std::size_t
bound_operation::scratch (std::size_t pixels,
                          const operation_frame &frame) const
{
  return memory (frame).bytes (pixels);
}

std::size_t
operation_memory::bytes (std::size_t pixels) const
{
  if (bytes_per_pixel > SIZE_MAX - managed_bytes_per_pixel)
    throw std::bad_alloc ();
  const auto per_pixel = bytes_per_pixel + managed_bytes_per_pixel;
  if (pixels && per_pixel > (SIZE_MAX - fixed_bytes) / pixels)
    throw std::bad_alloc ();
  return fixed_bytes + per_pixel * pixels;
}
}
