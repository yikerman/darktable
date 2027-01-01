/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ir/edit_binding.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

// marks a text for the translators. the desktop looks it up, and the headless
// layers do without GLib
#ifndef N_
#define N_(text) text
#endif

// what an author of an operation writes. a plain struct NAME_settings holds
// the settings with their defaults, and one list of fields says how each is
// saved, limited and shown. reading, writing and checking follow from it
namespace dt
{
template <class T> struct field;

// how one member of T is saved. numbers, switches, texts, arrays, assets and
// shapes are saved as they are, an enum as the number of its choice
template <class T> class member_of
{
public:
  std::function<field_value (const T &)> write;
  // false if the saved value cannot be one of this member
  std::function<bool (T &, const field_value &)> read;
  std::vector<field_spec> record{};
  bool enumerated = false; // needs the names of its choices

  // a pointer to a member, or a function to a member of a member
  template <class Access>
    requires std::is_lvalue_reference_v<std::invoke_result_t<Access, T &>>
  member_of (Access access)
  {
    using V = std::remove_cvref_t<std::invoke_result_t<Access, T &>>;
    enumerated = std::is_enum_v<V>;
    if constexpr (std::is_enum_v<V>)
      bind<std::int32_t> (
          access, [] (V v) { return std::int32_t (v); },
          [] (std::int32_t saved, V &v)
            {
              v = V (saved);
              return true;
            });
    else if constexpr (requires { std::tuple_size<V>::value; })
      bind<std::vector<float>> (
          access, [] (const V &v)
            { return std::vector<float> (v.begin (), v.end ()); },
          [] (const std::vector<float> &saved, V &v)
            {
              if (saved.size () != v.size ())
                return false;
              std::ranges::copy (saved, v.begin ());
              return true;
            });
    else
      bind<V> (
          access, [] (const V &v) { return v; },
          [] (const V &saved, V &v)
            {
              v = saved;
              return true;
            });
  }

  // a list of entries with fields of their own
  template <class R>
  member_of (std::vector<R> T::*member, const std::vector<field<R>> &fields);

  // any other type with a saved form
  template <class Access, class Save, class Load>
  member_of (Access access, Save save, Load load)
  {
    using V = std::remove_cvref_t<std::invoke_result_t<Access, T &>>;
    bind<std::remove_cvref_t<std::invoke_result_t<Save, const V &>>> (
        access, save, load);
  }

private:
  template <class Saved, class Access, class Save, class Load>
  void
  bind (Access access, Save save, Load load)
  {
    write = [=] (const T &x) -> field_value
      { return save (std::invoke (access, x)); };
    read = [=] (T &x, const field_value &value)
      {
        const auto *saved = std::get_if<Saved> (&value);
        return saved && load (*saved, std::invoke (access, x));
      };
  }
};

template <class T> struct field
{
  const char *key;
  member_of<T> value;
  const char *label;
  double min = 0, max = 1, step = 0; // zero step follows the displayed range
  unsigned digits = 2;
  std::vector<const char *> choices{};
  double display_scale = 1; // min, max and step are in authored units
  const char *tooltip = nullptr;
  double soft_min = min, soft_max = max;
  const char *suffix = nullptr;
  bool hidden = false;
  double reciprocal_step = 0;
  bool implicit = false;
};

namespace detail
{
template <class T>
std::vector<field_spec>
describe (const std::vector<field<T>> &fields)
{
  std::vector<field_spec> result;
  const T initial{};
  for (const auto &f : fields)
    {
      pre (!f.value.enumerated || !f.choices.empty ());
      pre (std::abs (f.display_scale) > 0 && f.step >= 0);
      pre (f.reciprocal_step == 0
           || (f.reciprocal_step > 0 && f.step == 0 && f.min > 0
               && f.display_scale > 0 && f.choices.empty ()));
      auto &spec = result.emplace_back (
          f.key, f.label, f.value.write (initial), f.min, f.max, f.step,
          f.digits, f.choices, f.display_scale, f.tooltip, f.soft_min,
          f.soft_max, f.suffix, f.hidden || f.implicit, f.value.record,
          f.reciprocal_step, f.implicit);
      if (!f.choices.empty ())
        {
          spec.min = spec.soft_min = 0;
          spec.max = spec.soft_max = double (f.choices.size () - 1);
          spec.step = 1;
        }
    }
  return result;
}

template <class T>
operation_fields
write (const std::vector<field<T>> &fields, const T &x)
{
  operation_fields result;
  for (const auto &f : fields)
    result.emplace (f.key, f.value.write (x));
  return result;
}

// the names and types of the fields are known to be right
template <class T>
bool
read (const std::vector<field<T>> &fields, const operation_fields &saved, T &x)
{
  for (const auto &f : fields)
    if (!f.value.read (x, saved.find (f.key)->second))
      return false;
  return true;
}
}

template <class T>
template <class R>
member_of<T>::member_of (std::vector<R> T::*member,
                         const std::vector<field<R>> &fields)
    : member_of (
          member,
          [=] (const std::vector<R> &entries)
            {
              std::vector<operation_record> saved;
              for (const auto &entry : entries)
                saved.push_back ({ detail::write (fields, entry) });
              return saved;
            },
          [=] (const std::vector<operation_record> &saved,
               std::vector<R> &entries)
            {
              entries.assign (saved.size (), {});
              for (std::size_t i = 0; i < saved.size (); ++i)
                if (!detail::read (fields, saved[i].fields, entries[i]))
                  return false;
              return true;
            })
{
  record = detail::describe (fields);
}

// settings that are saved as fields: those of an operation or of its view
template <class T>
parameter_spec
parameters (std::vector<field<T>> fields, bool (*valid) (const T &) = nullptr)
{
  parameter_spec spec;
  spec.fields = detail::describe (fields);
  spec.write = [=] (const typed_settings &x)
    { return detail::write (fields, x.as<T> ()); };
  spec.read
      = [=] (const operation_fields &saved) -> std::optional<typed_settings>
    {
      T x{};
      if (!detail::read (fields, saved, x) || (valid && !valid (x)))
        return {};
      return typed_settings (std::move (x));
    };
  return spec;
}

template <operation_settings T> struct operation_definition
{
  const char *label;
  color_model model;
  std::vector<field<T>> fields{};
  input_area (*needs) (const T &, const operation_frame &, output_area window)
      = nullptr;
  operation_memory (*memory) (const T &, const operation_frame &) = nullptr;
  std::optional<analysis_memory> (*analysis) (const T &,
                                              const operation_frame &)
      = nullptr;
  frame_change (*geometry) (const T &, const operation_frame &) = nullptr;
  bool blend_geometry = false;
  bool fixed_bounds = false;
  const char *(*frame_error) (const T &, const operation_frame &) = nullptr;
  T (*project) (const T &, const control_projection &) = nullptr;
  bool (*valid) (const T &) = nullptr;
  bool uses_target = false;
  bool output_effect = false;
  bool uses_variables = false;
  // without them, a mosaic for color_model::none and rgb otherwise
  std::optional<picture> reads{}, gives{};
  bool accepts_rgb = false;
  bool sensor_blend = false;
  bool writes_raster = false;
  double order = 0; // required, see operation_spec
  std::optional<initial_settings<T>> (*initial) (const input_facts &)
      = nullptr;
  const char *(*lacks) (const T &, const input_traits &) = nullptr;
  T (*adapt_mosaic) (T, std::optional<input_kind>, input_kind) = nullptr;
  bool (*unique) (const T &) = nullptr;
  sensor_readout (*readout) (const T &, const input_facts &) = nullptr;
  bool (*monochrome) (const T &) = nullptr;
  sensor_levels (*saturation) (const T &, const operation_frame &,
                               const sensor_levels &) = nullptr;
  bool (*histogram) (const T &) = nullptr;
  reading_domain reading = reading_domain::none;
  struct preset
  {
    const char *label;
    T settings;
    std::vector<std::string> keys{}; // empty applies all fields
    preset_options options{};
  };
  std::vector<preset> presets{};
  std::vector<operation_upgrade> upgrades{};
  std::optional<parameter_spec> view{};
  view_result view_kind = view_result::whole_picture;
  instance_policy instances = instance_policy::multiple;
  bool unsafe_copy = false;
  bool preserve_on_overwrite = false;
  bool scene_default = false;
  bool scene_workflow_preset = false;
  bool sensor_denoise = false;
  std::optional<pixel_workflow> workflow{};
  T (*preferred) (const preset_context &) = nullptr;
  bool (*purpose_variant) (const T &, render_purpose) = nullptr;
  std::optional<layer_filter> (*filter_layer) (const operation_values &)
      = nullptr;
  bool input_transfer = false;
  void (*couple) (operation_values &, const operation_fields &) = nullptr;

  operator operation_spec () const
  {
    // an unfit definition is a defect of the program, found at its start
    pre (!geometry || needs);
    pre (order > 0);
    operation_spec spec;
    static_cast<parameter_spec &> (spec) = parameters (fields, valid);
    pre (spec.parse (defaults (spec.fields)).has_value ());
    spec.name = T::name;
    spec.label = label;
    if constexpr (requires { T::aliases; })
      spec.aliases = T::aliases;
    spec.instances = instances;
    spec.input_transfer = input_transfer;
    spec.filter_layer = filter_layer;
    spec.couple = couple;
    spec.unsafe_copy = unsafe_copy;
    spec.preserve_on_overwrite = preserve_on_overwrite;
    spec.scene_default = scene_default;
    spec.scene_workflow_preset = scene_workflow_preset;
    spec.sensor_denoise = sensor_denoise;
    spec.workflow = workflow;
    if (preferred)
      spec.preferred
          = [f = preferred, write = spec.write] (const preset_context &context)
        { return write (typed_settings (f (context))); };
    spec.model = model;
    spec.reads = reads.value_or (model == color_model::none ? picture::mosaic
                                                            : picture::rgb);
    spec.gives = gives.value_or (spec.reads);
    pre (!accepts_rgb
         || (spec.reads == picture::mosaic && spec.gives == picture::mosaic));
    spec.accepts_rgb = accepts_rgb;
    pre (!sensor_blend
         || (spec.reads == picture::mosaic && spec.gives == picture::mosaic
             && !geometry));
    spec.sensor_blend = sensor_blend;
    pre (!blend_geometry
         || (geometry && model == color_model::rgb
             && spec.reads == spec.gives));
    spec.blend_geometry = blend_geometry;
    if (project)
      spec.project = [f = project] (const typed_settings &x,
                                    const control_projection &path)
        { return typed_settings (f (x.as<T> (), path)); };
    spec.writes_raster = writes_raster;
    pre ((spec.reads == picture::rgb) == (model != color_model::none)
         && spec.reads <= spec.gives);
    pre (std::ranges::count_if (
             spec.fields, [] (const field_spec &f)
               { return std::holds_alternative<layer_source> (f.initial); })
         <= 1);
    spec.order = order;
    spec.reading = reading;
    spec.uses_target = uses_target;
    pre (!output_effect || model == color_model::rgb);
    spec.output_effect = output_effect;
    spec.uses_variables = uses_variables;
    spec.upgrades = upgrades;
    spec.view = view;
    pre (view || view_kind == view_result::whole_picture);
    pre (view_kind != view_result::mask
         || (!writes_raster && spec.gives == picture::rgb));
    spec.view_kind = view_kind;
    if (purpose_variant)
      spec.purpose_variant = [f = purpose_variant] (const typed_settings &x,
                                                    render_purpose purpose)
        { return f (x.as<T> (), purpose); };
    if (needs)
      spec.needs
          = [f = needs] (const typed_settings &x, const operation_frame &frame,
                         output_area w) { return f (x.as<T> (), frame, w); };
    if (memory)
      spec.memory =
          [f = memory] (const typed_settings &x, const operation_frame &frame)
        { return f (x.as<T> (), frame); };
    if (analysis)
      spec.analysis = [f = analysis] (const typed_settings &x,
                                      const operation_frame &frame)
        { return f (x.as<T> (), frame); };
    if (geometry)
      spec.geometry = [f = geometry] (const typed_settings &x,
                                      const operation_frame &frame)
        { return f (x.as<T> (), frame); };
    spec.fixed_bounds = spec.preserves_frame () || fixed_bounds;
    if (frame_error)
      spec.frame_error = [f = frame_error] (const typed_settings &x,
                                            const operation_frame &frame)
        { return f (x.as<T> (), frame); };
    if (initial)
      spec.initial = [f = initial] (const input_facts &facts)
          -> std::optional<initial_settings<typed_settings>>
        {
          auto settings = f (facts);
          if (!settings)
            return {};
          return initial_settings{
            typed_settings (std::move (settings->params)), settings->enabled
          };
        };
    if (lacks)
      spec.lacks
          = [f = lacks] (const typed_settings &x, const input_traits &original)
        { return f (x.as<T> (), original); };
    if (adapt_mosaic)
      {
        pre (!spec.can_store_multiple () && spec.reads == picture::mosaic
             && spec.gives == picture::rgb);
        spec.adapt_mosaic
            = [f = adapt_mosaic] (const operation_values &values,
                                  std::optional<input_kind> from,
                                  input_kind to) -> operation_values
          { return f (values.as<T> (), from, to); };
      }
    if (unique)
      spec.unique
          = [f = unique] (const typed_settings &x) { return f (x.as<T> ()); };
    if (readout)
      spec.readout
          = [f = readout] (const typed_settings &x, const input_facts &facts)
        { return f (x.as<T> (), facts); };
    if (monochrome)
      spec.monochrome = [f = monochrome] (const typed_settings &x)
        { return f (x.as<T> ()); };
    if (saturation)
      spec.saturation = [f = saturation] (const typed_settings &x,
                                          const operation_frame &frame,
                                          const sensor_levels &levels)
        { return f (x.as<T> (), frame, levels); };
    if (histogram)
      spec.histogram = [f = histogram] (const typed_settings &x)
        { return f (x.as<T> ()); };
    for (const auto &p : presets)
      {
        auto saved = detail::write (fields, p.settings);
        pre (spec.parse (saved).has_value ());
        auto keys = p.keys;
        if (keys.empty ())
          for (const auto &field : fields)
            keys.emplace_back (field.key);
        for (const auto &key : keys)
          pre (saved.contains (key));
        spec.presets.push_back (
            { p.label, std::move (saved), std::move (keys), p.options });
      }
    return spec;
  }
};
}
